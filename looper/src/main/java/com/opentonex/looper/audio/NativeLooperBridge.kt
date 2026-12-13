package com.opentonex.looper.audio

import com.opentonex.looper.model.AudioDiagnostics
import com.opentonex.looper.model.CommandType
import com.opentonex.looper.model.LoopMode
import com.opentonex.looper.model.LooperState
import com.opentonex.looper.model.LooperTelemetry
import com.opentonex.looper.model.RoutingMode

fun interface DisconnectListener {
    fun onAudioDisconnected(errorCode: Int)
}

interface LooperNativeApi {
    fun create(): Long
    fun destroy(handle: Long)
    fun prepare(handle: Long, sampleRate: Double, maxBlockSize: Int, maxLayers: Int, maxLoopSeconds: Float)
    fun startAudio(
        handle: Long,
        routingMode: RoutingMode,
        inputDeviceId: Int,
        outputDeviceId: Int,
        useI16Fallback: Boolean
    ): Int
    fun startAudioUsbfsCapture(
        handle: Long,
        usbfsFd: Int,
        endpointAddress: Int,
        maxPacketSize: Int,
        subslotSize: Int,
        bitResolution: Int,
        channels: Int,
        outputDeviceId: Int,
        useI16Fallback: Boolean
    ): Int
    fun startAudioUsbfsDuplex(
        handle: Long,
        usbfsFd: Int,
        inEndpointAddress: Int,
        inMaxPacketSize: Int,
        inSubslotSize: Int,
        inBitResolution: Int,
        inChannels: Int,
        outEndpointAddress: Int,
        outMaxPacketSize: Int,
        outSubslotSize: Int,
        outBitResolution: Int,
        outChannels: Int
    ): Int
    fun stopAudio(handle: Long)
    fun sendCommand(handle: Long, commandType: CommandType, intArg: Int = 0, floatArg: Float = 0f): Boolean
    fun pollTelemetry(handle: Long): LooperTelemetry
    fun pollDiagnostics(handle: Long): AudioDiagnostics
    fun exportWav(handle: Long, filePath: String): String?
    fun setDisconnectListener(handle: Long, listener: DisconnectListener?)
}

class NativeLooperBridge : LooperNativeApi {
    private val telemetryInts = IntArray(11)
    private val telemetryFloats = FloatArray(5)
    private val diagLongs = LongArray(16)
    private val diagFloats = FloatArray(2)

    override fun create(): Long = nativeCreate()

    override fun destroy(handle: Long) {
        if (handle != 0L) {
            nativeDestroy(handle)
        }
    }

    override fun prepare(
        handle: Long,
        sampleRate: Double,
        maxBlockSize: Int,
        maxLayers: Int,
        maxLoopSeconds: Float
    ) {
        if (handle != 0L) {
            nativePrepare(handle, sampleRate, maxBlockSize, maxLayers, maxLoopSeconds)
        }
    }

    override fun startAudio(
        handle: Long,
        routingMode: RoutingMode,
        inputDeviceId: Int,
        outputDeviceId: Int,
        useI16Fallback: Boolean
    ): Int {
        if (handle == 0L) return -1
        return nativeStartAudio(handle, routingMode.nativeId, inputDeviceId, outputDeviceId, useI16Fallback)
    }

    override fun startAudioUsbfsCapture(
        handle: Long,
        usbfsFd: Int,
        endpointAddress: Int,
        maxPacketSize: Int,
        subslotSize: Int,
        bitResolution: Int,
        channels: Int,
        outputDeviceId: Int,
        useI16Fallback: Boolean
    ): Int {
        if (handle == 0L) return -1
        return nativeStartAudioUsbfsCapture(
            handle,
            usbfsFd,
            endpointAddress,
            maxPacketSize,
            subslotSize,
            bitResolution,
            channels,
            outputDeviceId,
            useI16Fallback
        )
    }

    override fun startAudioUsbfsDuplex(
        handle: Long,
        usbfsFd: Int,
        inEndpointAddress: Int,
        inMaxPacketSize: Int,
        inSubslotSize: Int,
        inBitResolution: Int,
        inChannels: Int,
        outEndpointAddress: Int,
        outMaxPacketSize: Int,
        outSubslotSize: Int,
        outBitResolution: Int,
        outChannels: Int
    ): Int {
        if (handle == 0L) return -1
        return nativeStartAudioUsbfsDuplex(
            handle,
            usbfsFd,
            inEndpointAddress,
            inMaxPacketSize,
            inSubslotSize,
            inBitResolution,
            inChannels,
            outEndpointAddress,
            outMaxPacketSize,
            outSubslotSize,
            outBitResolution,
            outChannels
        )
    }

    override fun stopAudio(handle: Long) {
        if (handle != 0L) {
            nativeStopAudio(handle)
        }
    }

    override fun sendCommand(handle: Long, commandType: CommandType, intArg: Int, floatArg: Float): Boolean {
        if (handle == 0L) return false
        return nativeSendCommand(handle, commandType.ordinal, intArg, floatArg)
    }

    override fun pollTelemetry(handle: Long): LooperTelemetry {
        if (handle == 0L) return LooperTelemetry()
        nativePollTelemetry(handle, telemetryInts, telemetryFloats)
        return LooperTelemetry(
            state = LooperState.fromOrdinal(telemetryInts[0]),
            mode = LoopMode.fromOrdinal(telemetryInts[1]),
            loopLengthSamples = telemetryInts[2],
            playheadSample = telemetryInts[3],
            activeLayerCount = telemetryInts[4],
            recordedLayerCount = telemetryInts[5],
            maxLayers = telemetryInts[6],
            currentBeat = telemetryInts[7],
            beatsPerBar = telemetryInts[8],
            metronomeEnabled = telemetryInts[9] != 0,
            inputMonitorEnabled = telemetryInts[10] != 0,
            inputPeakL = telemetryFloats[0],
            inputPeakR = telemetryFloats[1],
            outputPeakL = telemetryFloats[2],
            outputPeakR = telemetryFloats[3],
            bpm = telemetryFloats[4]
        )
    }

    override fun pollDiagnostics(handle: Long): AudioDiagnostics {
        if (handle == 0L) return AudioDiagnostics()
        nativePollDiagnostics(handle, diagLongs, diagFloats)
        return AudioDiagnostics(
            outputXRuns = diagLongs[0],
            inputXRuns = diagLongs[1],
            driftUnderruns = diagLongs[2],
            driftOverruns = diagLongs[3],
            framesPerBurst = diagLongs[4],
            sampleRate = diagLongs[5],
            isI16Output = diagLongs[6] != 0L,
            isRunning = diagLongs[7] != 0L,
            isDisconnected = diagLongs[8] != 0L,
            lastErrorCode = diagLongs[9].toInt(),
            estimatedLatencyMs = diagFloats[0],
            driftRatio = diagFloats[1],
            actualInputDeviceId = diagLongs[10].toInt(),
            actualOutputDeviceId = diagLongs[11].toInt(),
            usbfsFramesCaptured = diagLongs[12],
            usbfsPacketsError = diagLongs[13],
            usbfsLastErrno = diagLongs[14].toInt(),
            usbfsFramesPlayed = diagLongs[15]
        )
    }

    override fun exportWav(handle: Long, filePath: String): String? {
        if (handle == 0L) return "Invalid looper handle"
        return nativeExportWav(handle, filePath)
    }

    override fun setDisconnectListener(handle: Long, listener: DisconnectListener?) {
        if (handle != 0L) {
            nativeSetDisconnectListener(handle, listener)
        }
    }

    companion object {
        init {
            System.loadLibrary("tusb_looper_jni")
        }

        @JvmStatic
        private external fun nativeCreate(): Long

        @JvmStatic
        private external fun nativeDestroy(handle: Long)

        @JvmStatic
        private external fun nativePrepare(
            handle: Long,
            sampleRate: Double,
            maxBlockSize: Int,
            maxLayers: Int,
            maxLoopSeconds: Float
        )

        @JvmStatic
        private external fun nativeStartAudio(
            handle: Long,
            routingMode: Int,
            inputDeviceId: Int,
            outputDeviceId: Int,
            useI16Fallback: Boolean
        ): Int

        @JvmStatic
        private external fun nativeStartAudioUsbfsCapture(
            handle: Long,
            usbfsFd: Int,
            endpointAddress: Int,
            maxPacketSize: Int,
            subslotSize: Int,
            bitResolution: Int,
            channels: Int,
            outputDeviceId: Int,
            useI16Fallback: Boolean
        ): Int

        @JvmStatic
        private external fun nativeStartAudioUsbfsDuplex(
            handle: Long,
            usbfsFd: Int,
            inEndpointAddress: Int,
            inMaxPacketSize: Int,
            inSubslotSize: Int,
            inBitResolution: Int,
            inChannels: Int,
            outEndpointAddress: Int,
            outMaxPacketSize: Int,
            outSubslotSize: Int,
            outBitResolution: Int,
            outChannels: Int
        ): Int

        @JvmStatic
        private external fun nativeStopAudio(handle: Long)

        @JvmStatic
        private external fun nativeSendCommand(
            handle: Long,
            commandType: Int,
            intArg: Int,
            floatArg: Float
        ): Boolean

        @JvmStatic
        private external fun nativePollTelemetry(
            handle: Long,
            outInts: IntArray,
            outFloats: FloatArray
        )

        @JvmStatic
        private external fun nativePollDiagnostics(
            handle: Long,
            outLongs: LongArray,
            outFloats: FloatArray
        )

        @JvmStatic
        private external fun nativeExportWav(handle: Long, filePath: String): String?

        @JvmStatic
        private external fun nativeSetDisconnectListener(handle: Long, listener: DisconnectListener?)
    }
}
