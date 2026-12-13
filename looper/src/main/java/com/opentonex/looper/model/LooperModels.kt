package com.opentonex.looper.model

import com.opentonex.looper.audio.UsbAudioQuirkProfile
import com.opentonex.looper.midi.MidiTriggerBinding

enum class RoutingMode(val nativeId: Int) {
    MODE_A_DIRECT_RETURN(0),
    MODE_B_ADAPTER_PASSTHROUGH(1)
}

enum class LooperState {
    EMPTY,
    ARMED,
    RECORDING,
    PLAYING,
    OVERDUBBING,
    STOPPED;

    companion object {
        fun fromOrdinal(ordinal: Int): LooperState =
            entries.getOrElse(ordinal) { EMPTY }
    }
}

enum class LoopMode {
    CLASSIC,
    BARS,
    DYNAMIC;

    companion object {
        fun fromOrdinal(ordinal: Int): LoopMode =
            entries.getOrElse(ordinal) { CLASSIC }
    }
}

enum class CommandType {
    FOOTSWITCH_PRESS,
    RECORD,
    PLAY,
    STOP,
    OVERDUB,
    UNDO,
    REDO,
    CLEAR,
    SET_MODE,
    SET_BPM,
    SET_BARS,
    SET_TIME_SIG_NUMERATOR,
    SET_METRONOME_ENABLED,
    SET_METRONOME_GAIN,
    SET_INPUT_MONITOR_ENABLED,
    SET_OVERDUB_LATENCY_SAMPLES,
    SET_LOOP_GAIN,
    SET_INPUT_GAIN
}

data class LooperTelemetry(
    val state: LooperState = LooperState.EMPTY,
    val mode: LoopMode = LoopMode.CLASSIC,
    val loopLengthSamples: Int = 0,
    val playheadSample: Int = 0,
    val activeLayerCount: Int = 0,
    val recordedLayerCount: Int = 0,
    val maxLayers: Int = 8,
    val inputPeakL: Float = 0f,
    val inputPeakR: Float = 0f,
    val outputPeakL: Float = 0f,
    val outputPeakR: Float = 0f,
    val bpm: Float = 120f,
    val currentBeat: Int = 0,
    val beatsPerBar: Int = 4,
    val metronomeEnabled: Boolean = false,
    val inputMonitorEnabled: Boolean = false
)

data class AudioDiagnostics(
    val outputXRuns: Long = 0L,
    val inputXRuns: Long = 0L,
    val driftUnderruns: Long = 0L,
    val driftOverruns: Long = 0L,
    val framesPerBurst: Long = 0L,
    val sampleRate: Long = 0L,
    val isI16Output: Boolean = false,
    val isRunning: Boolean = false,
    val isDisconnected: Boolean = false,
    val lastErrorCode: Int = 0,
    val estimatedLatencyMs: Float = 0f,
    val driftRatio: Float = 1f,
    val actualInputDeviceId: Int = 0,
    val actualOutputDeviceId: Int = 0,
    val usbfsFramesCaptured: Long = 0L,
    val usbfsPacketsError: Long = 0L,
    val usbfsLastErrno: Int = 0,
    val usbfsFramesPlayed: Long = 0L
)

data class DetectedAudioDevice(
    val id: Int,
    val name: String,
    val isUsb: Boolean,
    val vendorId: Int? = null,
    val productId: Int? = null
)

data class UsbAudioDevices(
    val tonexInput: DetectedAudioDevice? = null,
    val tonexOutput: DetectedAudioDevice? = null,
    val monitorOutput: DetectedAudioDevice? = null,
    val monitorProfile: UsbAudioQuirkProfile? = null,
    val availableMonitorOutputs: List<DetectedAudioDevice> = emptyList(),
    val tonexUsbAttached: Boolean = false,
    val externalUsbAudioAttached: Boolean = false
)

data class LooperUiState(
    val engineRunning: Boolean = false,
    val routingMode: RoutingMode = RoutingMode.MODE_A_DIRECT_RETURN,
    val telemetry: LooperTelemetry = LooperTelemetry(),
    val diagnostics: AudioDiagnostics = AudioDiagnostics(),
    val detectedDevices: UsbAudioDevices = UsbAudioDevices(),
    val useI16Fallback: Boolean = false,
    val overdubLatencySamplesModeA: Int = 0,
    val overdubLatencySamplesModeB: Int = 0,
    val bars: Int = 4,
    val bpmSyncedWithPedal: Boolean = true,
    val statusMessage: String = "Idle",
    val lastExportPath: String? = null,
    val bindings: List<MidiTriggerBinding> = emptyList()
)
