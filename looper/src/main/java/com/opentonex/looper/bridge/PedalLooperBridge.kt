package com.opentonex.looper.bridge

import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

interface PedalLooperBridge {
    val pedalBpm: StateFlow<Int>
    val pedalConnected: StateFlow<Boolean>
    val directMonitorEnabled: StateFlow<Boolean>

    fun setPedalBpm(bpm: Int)
    fun setDirectMonitor(enabled: Boolean)
    fun selectSlot(slotIndex: Int)
    fun loadPreset(presetId: Int)
    fun toggleBypass()
}

sealed interface LooperMidiMessage {
    data class ControlChange(val channel: Int, val controller: Int, val value: Int) : LooperMidiMessage
    data class ProgramChange(val channel: Int, val program: Int) : LooperMidiMessage
}

object NoOpPedalLooperBridge : PedalLooperBridge {
    private val _pedalBpm = MutableStateFlow(120)
    override val pedalBpm: StateFlow<Int> = _pedalBpm.asStateFlow()

    private val _pedalConnected = MutableStateFlow(false)
    override val pedalConnected: StateFlow<Boolean> = _pedalConnected.asStateFlow()

    private val _directMonitorEnabled = MutableStateFlow(true)
    override val directMonitorEnabled: StateFlow<Boolean> = _directMonitorEnabled.asStateFlow()

    override fun setPedalBpm(bpm: Int) {
        _pedalBpm.value = bpm.coerceIn(40, 240)
    }

    override fun setDirectMonitor(enabled: Boolean) {
        _directMonitorEnabled.value = enabled
    }

    override fun selectSlot(slotIndex: Int) = Unit

    override fun loadPreset(presetId: Int) = Unit

    override fun toggleBypass() = Unit
}
