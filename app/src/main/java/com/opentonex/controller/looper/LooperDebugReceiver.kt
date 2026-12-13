package com.opentonex.controller.looper

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.util.Log
import com.opentonex.controller.connection.PedalConnection
import com.opentonex.controller.protocol.GlobalSetting
import com.opentonex.controller.repository.ConnectionState
import com.opentonex.controller.ui.PedalViewModel
import com.opentonex.looper.audio.UsbAudioDeviceFinder
import com.opentonex.looper.controller.LooperController
import com.opentonex.looper.model.RoutingMode
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import org.json.JSONObject

class LooperDebugReceiver(
    private val pedalViewModel: PedalViewModel,
    private val looperController: LooperController,
    private val deviceFinder: UsbAudioDeviceFinder,
    private val createRealConnection: suspend () -> PedalConnection?,
    private val scope: CoroutineScope
) : BroadcastReceiver() {

    override fun onReceive(context: Context, intent: Intent) {
        if (intent.action != ACTION) return
        val cmd = intent.getStringExtra("cmd")?.trim().orEmpty()
        Log.i(TAG, "cmd=$cmd")

        when (cmd) {
            "status" -> logStatus("status")
            "refresh_devices" -> {
                deviceFinder.refresh()
                logStatus("refresh_devices")
            }
            "connect_real" -> pedalViewModel.connectReal(createRealConnection)
            "start_a" -> {
                looperController.setRoutingMode(RoutingMode.MODE_A_DIRECT_RETURN)
                looperController.startEngine()
                logStatus("start_a")
            }
            "start_b" -> {
                looperController.setRoutingMode(RoutingMode.MODE_B_ADAPTER_PASSTHROUGH)
                looperController.startEngine()
                logStatus("start_b")
            }
            "stop" -> {
                looperController.stopEngine()
                logStatus("stop")
            }
            "record" -> looperController.record()
            "overdub" -> looperController.overdub()
            "play" -> looperController.play()
            "undo" -> looperController.undo()
            "redo" -> looperController.redo()
            "clear" -> looperController.clear()
            "direct_monitor_on" -> pedalViewModel.updateGlobalSetting(GlobalSetting.DIRECT_MONITOR, 1f)
            "direct_monitor_off" -> pedalViewModel.updateGlobalSetting(GlobalSetting.DIRECT_MONITOR, 0f)
            "i16_on" -> looperController.setUseI16Fallback(true)
            "i16_off" -> looperController.setUseI16Fallback(false)
            "set_bpm" -> {
                val bpm = intent.getIntExtra("val", 120).coerceIn(40, 240)
                looperController.setBpm(bpm.toFloat())
            }
            "soak_serial" -> {
                val count = intent.getIntExtra("count", 10).coerceIn(1, 50)
                val pendingResult = goAsync()
                scope.launch {
                    try {
                        val beforeDiag = looperController.uiState.value.diagnostics
                        var errors = 0
                        for (i in 0 until count) {
                            val bpm = if (i % 2 == 0) 124f else 128f
                            pedalViewModel.updateGlobalSetting(GlobalSetting.TEMPO, bpm)
                            delay(150)
                            if (pedalViewModel.error.value != null) errors++
                        }
                        delay(200)
                        val afterDiag = looperController.uiState.value.diagnostics
                        val obj = JSONObject()
                            .put("event", "soak_serial")
                            .put("writes", count)
                            .put("serialErrors", errors)
                            .put("xrunOutBefore", beforeDiag.outputXRuns)
                            .put("xrunOutAfter", afterDiag.outputXRuns)
                            .put("xrunInBefore", beforeDiag.inputXRuns)
                            .put("xrunInAfter", afterDiag.inputXRuns)
                        Log.i(TAG, obj.toString())
                    } finally {
                        pendingResult.finish()
                    }
                }
            }
        }
    }

    private fun logStatus(event: String) {
        deviceFinder.refresh()
        val ui = looperController.uiState.value
        val conn = pedalViewModel.state.value as? ConnectionState.Connected
        val raw = conn?.pedal?.rawState
        val dmByte = if (raw != null && raw.size > 7) raw[raw.size - 7].toInt() and 0xFF else -1

        val json = JSONObject()
            .put("event", event)
            .put("devicesSummary", deviceFinder.dumpAllDevicesSummary())
            .put("matchedTonexIn", ui.detectedDevices.tonexInput?.id ?: -1)
            .put("matchedTonexOut", ui.detectedDevices.tonexOutput?.id ?: -1)
            .put("matchedMonitorOut", ui.detectedDevices.monitorOutput?.id ?: -1)
            .put("monitorProfile", ui.detectedDevices.monitorProfile?.displayName ?: "")
            .put("availableMonitorOutputsCount", ui.detectedDevices.availableMonitorOutputs.size)
            .put("tonexUsbAttached", ui.detectedDevices.tonexUsbAttached)
            .put("externalUsbAudioAttached", ui.detectedDevices.externalUsbAudioAttached)
            .put("pedalConnected", conn != null)
            .put("pedalTempo", conn?.pedal?.tempo ?: -1)
            .put("pedalDirectMonitor", conn?.pedal?.directMonitor ?: false)
            .put("pedalDirectMonitorByte", dmByte)
            .put("engineRunning", ui.engineRunning)
            .put("routingMode", ui.routingMode.name)
            .put("looperState", ui.telemetry.state.name)
            .put("loopLengthSamples", ui.telemetry.loopLengthSamples)
            .put("activeLayers", ui.telemetry.activeLayerCount)
            .put("statusMessage", ui.statusMessage)
            .put("actualInputDeviceId", ui.diagnostics.actualInputDeviceId)
            .put("actualOutputDeviceId", ui.diagnostics.actualOutputDeviceId)
            .put("sampleRate", ui.diagnostics.sampleRate)
            .put("framesPerBurst", ui.diagnostics.framesPerBurst)
            .put("outputXRuns", ui.diagnostics.outputXRuns)
            .put("inputXRuns", ui.diagnostics.inputXRuns)
            .put("driftUnderruns", ui.diagnostics.driftUnderruns)
            .put("driftOverruns", ui.diagnostics.driftOverruns)
            .put("estimatedLatencyMs", ui.diagnostics.estimatedLatencyMs.toDouble())
            .put("isI16Output", ui.diagnostics.isI16Output)
            .put("isDisconnected", ui.diagnostics.isDisconnected)
            .put("usbfsFramesCaptured", ui.diagnostics.usbfsFramesCaptured)
            .put("usbfsFramesPlayed", ui.diagnostics.usbfsFramesPlayed)
            .put("usbfsPacketsError", ui.diagnostics.usbfsPacketsError)
            .put("usbfsLastErrno", ui.diagnostics.usbfsLastErrno)

        Log.i(TAG, json.toString())
    }

    companion object {
        const val ACTION = "com.opentonex.looper.DEBUG"
        const val TAG = "TusbVerify"
    }
}
