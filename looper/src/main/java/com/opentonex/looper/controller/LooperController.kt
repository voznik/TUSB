package com.opentonex.looper.controller

import android.content.Context
import com.opentonex.looper.audio.DisconnectListener
import com.opentonex.looper.audio.LooperNativeApi
import com.opentonex.looper.audio.UsbAudioDeviceFinder
import com.opentonex.looper.audio.UsbfsTonexSession
import com.opentonex.looper.bridge.LooperMidiMessage
import com.opentonex.looper.bridge.PedalLooperBridge
import com.opentonex.looper.midi.LooperMidiAction
import com.opentonex.looper.midi.MidiTriggerBinding
import com.opentonex.looper.midi.UnifiedMidiRouter
import com.opentonex.looper.model.CommandType
import com.opentonex.looper.model.LoopMode
import com.opentonex.looper.model.LooperUiState
import com.opentonex.looper.model.RoutingMode
import com.opentonex.looper.model.UsbAudioDevices
import com.opentonex.looper.service.LooperAudioService
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

class LooperController(
    private val nativeApi: LooperNativeApi,
    private val pedalBridge: PedalLooperBridge,
    private val deviceFinder: UsbAudioDeviceFinder? = null,
    private val appContext: Context? = null,
    private val scope: CoroutineScope = CoroutineScope(SupervisorJob() + Dispatchers.Default),
    private val clockMs: () -> Long = System::currentTimeMillis
) {
    private val _uiState = MutableStateFlow(LooperUiState())
    val uiState: StateFlow<LooperUiState> = _uiState.asStateFlow()

    val midiRouter: UnifiedMidiRouter = UnifiedMidiRouter(
        onLooperAction = ::handleMidiAction,
        pedalBridge = pedalBridge,
        clockMs = clockMs
    )

    private var nativeHandle: Long = 0L
    private var usbfsSession: UsbfsTonexSession? = null
    private var pollingJob: Job? = null
    private var deviceCollectionJob: Job? = null
    private var pedalBpmCollectionJob: Job? = null
    private var released = false

    init {
        _uiState.update { it.copy(bindings = midiRouter.getBindings()) }
        ensureHandle()
        observeDevices()
        observePedalBpm()
    }

    private fun ensureHandle(): Long {
        if (nativeHandle == 0L && !released) {
            nativeHandle = nativeApi.create()
            if (nativeHandle != 0L) {
                nativeApi.prepare(
                    handle = nativeHandle,
                    sampleRate = DEFAULT_SAMPLE_RATE,
                    maxBlockSize = DEFAULT_MAX_BLOCK_SIZE,
                    maxLayers = DEFAULT_MAX_LAYERS,
                    maxLoopSeconds = DEFAULT_MAX_LOOP_SECONDS
                )
                nativeApi.setDisconnectListener(
                    nativeHandle,
                    DisconnectListener { errorCode -> onAudioDisconnected(errorCode) }
                )
            }
        }
        return nativeHandle
    }

    private fun observeDevices() {
        val finder = deviceFinder ?: return
        deviceCollectionJob = scope.launch {
            finder.devices.collect { devices ->
                _uiState.update { it.copy(detectedDevices = devices) }
            }
        }
    }

    private fun observePedalBpm() {
        pedalBpmCollectionJob = scope.launch {
            pedalBridge.pedalBpm.collect { bpm ->
                val state = _uiState.value
                if (state.bpmSyncedWithPedal && nativeHandle != 0L) {
                    nativeApi.sendCommand(nativeHandle, CommandType.SET_BPM, floatArg = bpm.toFloat())
                }
            }
        }
    }

    fun updateDetectedDevices(devices: UsbAudioDevices) {
        _uiState.update { it.copy(detectedDevices = devices) }
    }

    fun startEngine(): Boolean {
        val handle = ensureHandle()
        if (handle == 0L) {
            _uiState.update { it.copy(statusMessage = "Failed to create native looper engine") }
            return false
        }

        val state = _uiState.value
        val devices = state.detectedDevices
        val inputId = devices.tonexInput?.id ?: UNSPECIFIED_DEVICE_ID
        val outputId = when (state.routingMode) {
            RoutingMode.MODE_A_DIRECT_RETURN -> devices.tonexOutput?.id ?: UNSPECIFIED_DEVICE_ID
            RoutingMode.MODE_B_ADAPTER_PASSTHROUGH -> devices.monitorOutput?.id ?: UNSPECIFIED_DEVICE_ID
        }
        val effectiveUseI16 = state.useI16Fallback ||
            (state.routingMode == RoutingMode.MODE_B_ADAPTER_PASSTHROUGH &&
                devices.monitorProfile?.recommendI16Fallback == true)

        applyRoutingPreconditions(handle, state.routingMode, state)

        var usbfsFallbackWarning: String? = null
        if (state.routingMode == RoutingMode.MODE_A_DIRECT_RETURN &&
            (devices.tonexInput == null || devices.tonexOutput == null) &&
            devices.tonexUsbAttached &&
            appContext != null
        ) {
            val session = usbfsSession ?: UsbfsTonexSession(appContext).also { usbfsSession = it }
            val opened = session.openDuplexStreams(DEFAULT_SAMPLE_RATE.toInt())
            if (opened != null) {
                val usbfsResult = nativeApi.startAudioUsbfsDuplex(
                    handle = handle,
                    usbfsFd = opened.fd,
                    inEndpointAddress = opened.recordStream.endpointAddress,
                    inMaxPacketSize = opened.recordStream.maxPacketSize,
                    inSubslotSize = opened.recordStream.subslotSize,
                    inBitResolution = opened.recordStream.bitResolution,
                    inChannels = opened.recordStream.channels,
                    outEndpointAddress = opened.playbackStream.endpointAddress,
                    outMaxPacketSize = opened.playbackStream.maxPacketSize,
                    outSubslotSize = opened.playbackStream.subslotSize,
                    outBitResolution = opened.playbackStream.bitResolution,
                    outChannels = opened.playbackStream.channels
                )
                if (usbfsResult == 0) {
                    LooperAudioService.start(appContext)
                    _uiState.update {
                        it.copy(
                            engineRunning = true,
                            statusMessage = "Mode A • ToneX USBFS Duplex"
                        )
                    }
                    startPolling()
                    return true
                } else {
                    session.close()
                    usbfsFallbackWarning = "USBFS duplex start failed (code $usbfsResult); fell back to Android audio"
                }
            } else {
                session.close()
                usbfsFallbackWarning = "USBFS duplex open failed (check USB permission); fell back to Android audio"
            }
        } else if (state.routingMode == RoutingMode.MODE_B_ADAPTER_PASSTHROUGH &&
            devices.tonexInput == null &&
            devices.tonexUsbAttached &&
            appContext != null
        ) {
            val session = usbfsSession ?: UsbfsTonexSession(appContext).also { usbfsSession = it }
            val opened = session.openRecordStream(DEFAULT_SAMPLE_RATE.toInt())
            if (opened != null) {
                val usbfsResult = nativeApi.startAudioUsbfsCapture(
                    handle = handle,
                    usbfsFd = opened.fd,
                    endpointAddress = opened.recordStream.endpointAddress,
                    maxPacketSize = opened.recordStream.maxPacketSize,
                    subslotSize = opened.recordStream.subslotSize,
                    bitResolution = opened.recordStream.bitResolution,
                    channels = opened.recordStream.channels,
                    outputDeviceId = outputId,
                    useI16Fallback = effectiveUseI16
                )
                if (usbfsResult == 0) {
                    LooperAudioService.start(appContext)
                    val outLabel = devices.monitorProfile?.displayName
                        ?: devices.monitorOutput?.name?.ifBlank { "USB Monitor" }
                        ?: "USB Monitor"
                    _uiState.update {
                        it.copy(
                            engineRunning = true,
                            statusMessage = "Running (Mode B — ToneX USBFS + $outLabel)"
                        )
                    }
                    startPolling()
                    return true
                } else {
                    session.close()
                    usbfsFallbackWarning = "USBFS ISO start failed (code $usbfsResult); fell back to Android audio"
                }
            } else {
                session.close()
                usbfsFallbackWarning = "USBFS ISO open failed (check USB permission); fell back to Android audio"
            }
        }

        val result = nativeApi.startAudio(
            handle = handle,
            routingMode = state.routingMode,
            inputDeviceId = inputId,
            outputDeviceId = outputId,
            useI16Fallback = effectiveUseI16
        )

        if (result == 0) {
            appContext?.let { LooperAudioService.start(it) }
            val status = when {
                usbfsFallbackWarning != null ->
                    "Running (${modeLabel(state.routingMode)}) — Warning: $usbfsFallbackWarning"
                devices.tonexInput == null && devices.tonexUsbAttached && devices.monitorOutput != null ->
                    "Warning: ToneX USB Audio hidden by Android (external USB audio holds single slot) — input fell back to phone mic!"
                devices.tonexInput == null ->
                    "Running (${modeLabel(state.routingMode)}) — Warning: ToneX USB Input not found (using phone mic)"
                else ->
                    "Running (${modeLabel(state.routingMode)})"
            }
            _uiState.update {
                it.copy(
                    engineRunning = true,
                    statusMessage = status
                )
            }
            startPolling()
            return true
        } else {
            _uiState.update {
                it.copy(
                    engineRunning = false,
                    statusMessage = "Audio start failed (code $result)"
                )
            }
            return false
        }
    }

    fun stopEngine() {
        pollingJob?.cancel()
        pollingJob = null

        if (nativeHandle != 0L) {
            nativeApi.stopAudio(nativeHandle)
        }
        usbfsSession?.close()
        appContext?.let { LooperAudioService.stop(it) }
        _uiState.update {
            it.copy(
                engineRunning = false,
                statusMessage = "Stopped"
            )
        }
    }

    fun setRoutingMode(mode: RoutingMode) {
        val current = _uiState.value
        if (current.routingMode == mode) return

        val wasRunning = current.engineRunning
        if (wasRunning && nativeHandle != 0L) {
            pollingJob?.cancel()
            pollingJob = null
            nativeApi.stopAudio(nativeHandle)
        }
        usbfsSession?.close()

        _uiState.update {
            it.copy(
                routingMode = mode,
                statusMessage = if (wasRunning) "Switching to ${modeLabel(mode)}..." else "Mode: ${modeLabel(mode)}"
            )
        }

        if (wasRunning) {
            startEngine()
        } else if (nativeHandle != 0L) {
            applyRoutingPreconditions(nativeHandle, mode, _uiState.value)
        }
    }

    fun toggleRoutingMode() {
        val next = when (_uiState.value.routingMode) {
            RoutingMode.MODE_A_DIRECT_RETURN -> RoutingMode.MODE_B_ADAPTER_PASSTHROUGH
            RoutingMode.MODE_B_ADAPTER_PASSTHROUGH -> RoutingMode.MODE_A_DIRECT_RETURN
        }
        setRoutingMode(next)
    }

    fun setUseI16Fallback(enabled: Boolean) {
        val wasRunning = _uiState.value.engineRunning
        if (_uiState.value.useI16Fallback == enabled) return
        _uiState.update { it.copy(useI16Fallback = enabled) }
        if (wasRunning) {
            stopEngine()
            startEngine()
        }
    }

    fun setOverdubLatencySamples(mode: RoutingMode, samples: Int) {
        val clamped = samples.coerceAtLeast(0)
        _uiState.update {
            when (mode) {
                RoutingMode.MODE_A_DIRECT_RETURN -> it.copy(overdubLatencySamplesModeA = clamped)
                RoutingMode.MODE_B_ADAPTER_PASSTHROUGH -> it.copy(overdubLatencySamplesModeB = clamped)
            }
        }
        if (_uiState.value.routingMode == mode && nativeHandle != 0L) {
            nativeApi.sendCommand(nativeHandle, CommandType.SET_OVERDUB_LATENCY_SAMPLES, intArg = clamped)
        }
    }

    fun setBpm(bpm: Float, syncWithPedal: Boolean = _uiState.value.bpmSyncedWithPedal) {
        val clamped = bpm.coerceIn(40f, 240f)
        if (nativeHandle != 0L) {
            nativeApi.sendCommand(nativeHandle, CommandType.SET_BPM, floatArg = clamped)
        }
        if (syncWithPedal) {
            pedalBridge.setPedalBpm(clamped.toInt())
        }
    }

    fun setBpmSyncedWithPedal(synced: Boolean) {
        _uiState.update { it.copy(bpmSyncedWithPedal = synced) }
        if (synced && nativeHandle != 0L) {
            val pedalBpm = pedalBridge.pedalBpm.value
            nativeApi.sendCommand(nativeHandle, CommandType.SET_BPM, floatArg = pedalBpm.toFloat())
        }
    }

    fun setLoopMode(mode: LoopMode) {
        if (nativeHandle != 0L) {
            nativeApi.sendCommand(nativeHandle, CommandType.SET_MODE, intArg = mode.ordinal)
        }
    }

    fun setBars(bars: Int) {
        val clamped = bars.coerceIn(1, 64)
        _uiState.update { it.copy(bars = clamped) }
        if (nativeHandle != 0L) {
            nativeApi.sendCommand(nativeHandle, CommandType.SET_BARS, intArg = clamped)
        }
    }

    fun setMetronomeEnabled(enabled: Boolean) {
        if (nativeHandle != 0L) {
            nativeApi.sendCommand(
                nativeHandle,
                CommandType.SET_METRONOME_ENABLED,
                intArg = if (enabled) 1 else 0
            )
        }
    }

    fun setLoopGain(gain: Float) {
        if (nativeHandle != 0L) {
            nativeApi.sendCommand(nativeHandle, CommandType.SET_LOOP_GAIN, floatArg = gain.coerceIn(0f, 2f))
        }
    }

    fun setInputGain(gain: Float) {
        if (nativeHandle != 0L) {
            nativeApi.sendCommand(nativeHandle, CommandType.SET_INPUT_GAIN, floatArg = gain.coerceIn(0f, 2f))
        }
    }

    fun footswitchPress() {
        sendSimpleCommand(CommandType.FOOTSWITCH_PRESS)
    }

    fun record() {
        sendSimpleCommand(CommandType.RECORD)
    }

    fun play() {
        sendSimpleCommand(CommandType.PLAY)
    }

    fun stop() {
        sendSimpleCommand(CommandType.STOP)
    }

    fun overdub() {
        sendSimpleCommand(CommandType.OVERDUB)
    }

    fun undo() {
        sendSimpleCommand(CommandType.UNDO)
    }

    fun redo() {
        sendSimpleCommand(CommandType.REDO)
    }

    fun clear() {
        sendSimpleCommand(CommandType.CLEAR)
    }

    fun onMidiMessage(message: LooperMidiMessage): Boolean = midiRouter.onMidiMessage(message)

    fun updateBindings(bindings: List<MidiTriggerBinding>) {
        midiRouter.setBindings(bindings)
        _uiState.update { it.copy(bindings = midiRouter.getBindings()) }
    }

    fun exportWav(directory: File): String? {
        val handle = nativeHandle
        if (handle == 0L) {
            _uiState.update { it.copy(statusMessage = "Engine not initialized") }
            return "Engine not initialized"
        }
        if (!directory.exists()) {
            directory.mkdirs()
        }
        val stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date(clockMs()))
        val outFile = File(directory, "tusb_loop_$stamp.wav")
        val error = nativeApi.exportWav(handle, outFile.absolutePath)
        if (error == null) {
            _uiState.update {
                it.copy(
                    lastExportPath = outFile.absolutePath,
                    statusMessage = "Exported ${outFile.name}"
                )
            }
        } else {
            _uiState.update { it.copy(statusMessage = "Export failed: $error") }
        }
        return error
    }

    fun onAudioDisconnected(errorCode: Int) {
        pollingJob?.cancel()
        pollingJob = null

        if (nativeHandle != 0L) {
            nativeApi.stopAudio(nativeHandle)
        }
        usbfsSession?.close()
        appContext?.let { LooperAudioService.stop(it) }

        val wasModeB = _uiState.value.routingMode == RoutingMode.MODE_B_ADAPTER_PASSTHROUGH
        val nextMode = if (wasModeB) RoutingMode.MODE_A_DIRECT_RETURN else _uiState.value.routingMode
        val msg = if (wasModeB) {
            "USB audio disconnected (code $errorCode); fell back to Mode A"
        } else {
            "USB audio disconnected (code $errorCode)"
        }

        _uiState.update {
            it.copy(
                engineRunning = false,
                routingMode = nextMode,
                statusMessage = msg
            )
        }
    }

    fun release() {
        if (released) return
        released = true
        stopEngine()
        deviceCollectionJob?.cancel()
        pedalBpmCollectionJob?.cancel()
        if (nativeHandle != 0L) {
            nativeApi.setDisconnectListener(nativeHandle, null)
            nativeApi.destroy(nativeHandle)
            nativeHandle = 0L
        }
        scope.cancel()
    }

    private fun applyRoutingPreconditions(handle: Long, mode: RoutingMode, state: LooperUiState) {
        when (mode) {
            RoutingMode.MODE_A_DIRECT_RETURN -> {
                pedalBridge.setDirectMonitor(true)
                nativeApi.sendCommand(handle, CommandType.SET_INPUT_MONITOR_ENABLED, intArg = 0)
                nativeApi.sendCommand(
                    handle,
                    CommandType.SET_OVERDUB_LATENCY_SAMPLES,
                    intArg = state.overdubLatencySamplesModeA
                )
            }
            RoutingMode.MODE_B_ADAPTER_PASSTHROUGH -> {
                nativeApi.sendCommand(handle, CommandType.SET_INPUT_MONITOR_ENABLED, intArg = 1)
                nativeApi.sendCommand(
                    handle,
                    CommandType.SET_OVERDUB_LATENCY_SAMPLES,
                    intArg = state.overdubLatencySamplesModeB
                )
            }
        }
    }

    private fun handleMidiAction(action: LooperMidiAction) {
        when (action) {
            LooperMidiAction.FOOTSWITCH -> footswitchPress()
            LooperMidiAction.RECORD -> record()
            LooperMidiAction.PLAY -> play()
            LooperMidiAction.STOP -> stop()
            LooperMidiAction.OVERDUB -> overdub()
            LooperMidiAction.UNDO -> undo()
            LooperMidiAction.REDO -> redo()
            LooperMidiAction.CLEAR -> clear()
            LooperMidiAction.TOGGLE_METRONOME -> {
                val next = !_uiState.value.telemetry.metronomeEnabled
                setMetronomeEnabled(next)
            }
            LooperMidiAction.TOGGLE_ROUTING_MODE -> toggleRoutingMode()
        }
    }

    private fun sendSimpleCommand(commandType: CommandType) {
        if (nativeHandle != 0L) {
            nativeApi.sendCommand(nativeHandle, commandType)
        }
    }

    private fun startPolling() {
        pollingJob?.cancel()
        pollingJob = scope.launch {
            while (isActive) {
                val handle = nativeHandle
                if (handle != 0L) {
                    val telemetry = nativeApi.pollTelemetry(handle)
                    val diagnostics = nativeApi.pollDiagnostics(handle)
                    _uiState.update {
                        it.copy(
                            telemetry = telemetry,
                            diagnostics = diagnostics
                        )
                    }
                }
                delay(POLL_INTERVAL_MS)
            }
        }
    }

    private fun modeLabel(mode: RoutingMode): String = when (mode) {
        RoutingMode.MODE_A_DIRECT_RETURN -> "Mode A"
        RoutingMode.MODE_B_ADAPTER_PASSTHROUGH -> "Mode B"
    }

    companion object {
        const val UNSPECIFIED_DEVICE_ID = 0
        const val DEFAULT_SAMPLE_RATE = 44100.0
        const val DEFAULT_MAX_BLOCK_SIZE = 1024
        const val DEFAULT_MAX_LAYERS = 8
        const val DEFAULT_MAX_LOOP_SECONDS = 120f
        const val POLL_INTERVAL_MS = 33L
    }
}
