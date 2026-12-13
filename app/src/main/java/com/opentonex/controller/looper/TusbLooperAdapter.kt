package com.opentonex.controller.looper

import com.opentonex.controller.domain.Slot
import com.opentonex.controller.midi.MidiController
import com.opentonex.controller.midi.MidiMessage
import com.opentonex.controller.protocol.GlobalSetting
import com.opentonex.controller.repository.ConnectionState
import com.opentonex.controller.ui.PedalViewModel
import com.opentonex.looper.bridge.LooperMidiMessage
import com.opentonex.looper.bridge.PedalLooperBridge
import com.opentonex.looper.controller.LooperController
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.flow.SharingStarted
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.map
import kotlinx.coroutines.flow.stateIn

class TusbLooperAdapter(
    private val pedalViewModel: PedalViewModel,
    scope: CoroutineScope
) : PedalLooperBridge {

    override val pedalBpm: StateFlow<Int> = pedalViewModel.state
        .map { state -> (state as? ConnectionState.Connected)?.pedal?.tempo ?: 120 }
        .stateIn(scope, SharingStarted.Eagerly, 120)

    override val pedalConnected: StateFlow<Boolean> = pedalViewModel.state
        .map { state -> state is ConnectionState.Connected }
        .stateIn(scope, SharingStarted.Eagerly, false)

    override val directMonitorEnabled: StateFlow<Boolean> = pedalViewModel.state
        .map { state -> (state as? ConnectionState.Connected)?.pedal?.directMonitor ?: true }
        .stateIn(scope, SharingStarted.Eagerly, true)

    override fun setPedalBpm(bpm: Int) {
        pedalViewModel.updateGlobalSetting(
            GlobalSetting.TEMPO,
            bpm.coerceIn(40, 240).toFloat()
        )
    }

    override fun setDirectMonitor(enabled: Boolean) {
        pedalViewModel.updateGlobalSetting(
            GlobalSetting.DIRECT_MONITOR,
            if (enabled) 1f else 0f
        )
    }

    override fun selectSlot(slotIndex: Int) {
        val slot = Slot.entries.getOrNull(slotIndex) ?: return
        pedalViewModel.selectSlot(slot)
    }

    override fun loadPreset(presetId: Int) {
        pedalViewModel.loadPresetToActiveSlot(presetId)
    }

    override fun toggleBypass() {
        pedalViewModel.toggleBypass()
    }

    fun attachMidi(midiController: MidiController, looperController: LooperController) {
        midiController.messageInterceptor = { msg ->
            val looperMsg = when (msg) {
                is MidiMessage.ControlChange ->
                    LooperMidiMessage.ControlChange(msg.channel, msg.controller, msg.value)
                is MidiMessage.ProgramChange ->
                    LooperMidiMessage.ProgramChange(msg.channel, msg.program)
            }
            looperController.onMidiMessage(looperMsg)
        }
    }
}
