package com.opentonex.looper

import com.opentonex.looper.bridge.LooperMidiMessage
import com.opentonex.looper.bridge.PedalLooperBridge
import com.opentonex.looper.midi.LooperMidiAction
import com.opentonex.looper.midi.MacroStep
import com.opentonex.looper.midi.MidiTriggerBinding
import com.opentonex.looper.midi.UnifiedMidiRouter
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class UnifiedMidiRouterTest {

    private class FakePedalBridge : PedalLooperBridge {
        override val pedalBpm: StateFlow<Int> = MutableStateFlow(120)
        override val pedalConnected: StateFlow<Boolean> = MutableStateFlow(true)
        override val directMonitorEnabled: StateFlow<Boolean> = MutableStateFlow(true)

        val loadedPresets = mutableListOf<Int>()
        val selectedSlots = mutableListOf<Int>()
        var bypassToggleCount = 0

        override fun setPedalBpm(bpm: Int) = Unit
        override fun setDirectMonitor(enabled: Boolean) = Unit
        override fun selectSlot(slotIndex: Int) {
            selectedSlots.add(slotIndex)
        }
        override fun loadPreset(presetId: Int) {
            loadedPresets.add(presetId)
        }
        override fun toggleBypass() {
            bypassToggleCount++
        }
    }

    @Test
    fun `cc rising edge fires once and debounces rapid re-triggers`() {
        var nowMs = 1000L
        val actions = mutableListOf<LooperMidiAction>()
        val router = UnifiedMidiRouter(
            onLooperAction = { actions.add(it) },
            pedalBridge = FakePedalBridge(),
            clockMs = { nowMs },
            debounceMs = 80L
        )

        // Value below threshold does not fire
        assertTrue(router.onMidiMessage(LooperMidiMessage.ControlChange(0, 20, 0)))
        assertTrue(actions.isEmpty())

        // Rising edge >= 64 fires
        assertTrue(router.onMidiMessage(LooperMidiMessage.ControlChange(0, 20, 127)))
        assertEquals(listOf(LooperMidiAction.FOOTSWITCH), actions)

        // Held >= 64 does not re-fire
        nowMs += 20L
        assertTrue(router.onMidiMessage(LooperMidiMessage.ControlChange(0, 20, 127)))
        assertEquals(1, actions.size)

        // Release < 64 then immediate re-press within debounce window (< 80ms) is ignored
        assertTrue(router.onMidiMessage(LooperMidiMessage.ControlChange(0, 20, 0)))
        nowMs += 40L
        assertTrue(router.onMidiMessage(LooperMidiMessage.ControlChange(0, 20, 127)))
        assertEquals(1, actions.size)

        // Release and press after debounce window (>= 80ms) fires again
        assertTrue(router.onMidiMessage(LooperMidiMessage.ControlChange(0, 20, 0)))
        nowMs += 80L
        assertTrue(router.onMidiMessage(LooperMidiMessage.ControlChange(0, 20, 64)))
        assertEquals(listOf(LooperMidiAction.FOOTSWITCH, LooperMidiAction.FOOTSWITCH), actions)
    }

    @Test
    fun `program change triggers macro combining looper overdub and tonex preset`() {
        val nowMs = 5000L
        val actions = mutableListOf<LooperMidiAction>()
        val pedal = FakePedalBridge()
        val router = UnifiedMidiRouter(
            onLooperAction = { actions.add(it) },
            pedalBridge = pedal,
            clockMs = { nowMs }
        )

        router.addBinding(
            MidiTriggerBinding(
                id = "pc_3_overdub_preset",
                label = "Overdub + Lead",
                isProgramChange = true,
                number = 3,
                steps = listOf(
                    MacroStep.Looper(LooperMidiAction.OVERDUB),
                    MacroStep.PedalPreset(7)
                ),
                consumeMessage = true
            )
        )

        val consumed = router.onMidiMessage(LooperMidiMessage.ProgramChange(channel = 0, program = 3))
        assertTrue(consumed)
        assertEquals(listOf(LooperMidiAction.OVERDUB), actions)
        assertEquals(listOf(7), pedal.loadedPresets)
    }

    @Test
    fun `consumeMessage false passes through while still executing action`() {
        val actions = mutableListOf<LooperMidiAction>()
        val router = UnifiedMidiRouter(
            onLooperAction = { actions.add(it) },
            pedalBridge = FakePedalBridge(),
            clockMs = { 2000L }
        )

        router.setBindings(
            listOf(
                MidiTriggerBinding(
                    id = "cc30_passthrough",
                    label = "Undo Pass-through",
                    isProgramChange = false,
                    number = 30,
                    steps = listOf(MacroStep.Looper(LooperMidiAction.UNDO)),
                    consumeMessage = false
                )
            )
        )

        val consumed = router.onMidiMessage(LooperMidiMessage.ControlChange(0, 30, 127))
        assertFalse(consumed)
        assertEquals(listOf(LooperMidiAction.UNDO), actions)

        // Unbound message also returns false
        assertFalse(router.onMidiMessage(LooperMidiMessage.ControlChange(0, 99, 127)))
    }
}
