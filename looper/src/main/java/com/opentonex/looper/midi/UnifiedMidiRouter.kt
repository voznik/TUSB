package com.opentonex.looper.midi

import com.opentonex.looper.bridge.LooperMidiMessage
import com.opentonex.looper.bridge.PedalLooperBridge

enum class LooperMidiAction {
    FOOTSWITCH,
    RECORD,
    PLAY,
    STOP,
    OVERDUB,
    UNDO,
    REDO,
    CLEAR,
    TOGGLE_METRONOME,
    TOGGLE_ROUTING_MODE
}

sealed interface MacroStep {
    data class Looper(val action: LooperMidiAction) : MacroStep
    data class PedalPreset(val presetId: Int) : MacroStep
    data class PedalSlot(val slotIndex: Int) : MacroStep
    data object PedalToggleBypass : MacroStep
}

data class MidiTriggerBinding(
    val id: String,
    val label: String,
    val isProgramChange: Boolean,
    val number: Int,
    val steps: List<MacroStep>,
    val consumeMessage: Boolean = true
)

class UnifiedMidiRouter(
    private val onLooperAction: (LooperMidiAction) -> Unit,
    private val pedalBridge: PedalLooperBridge,
    private val clockMs: () -> Long = System::currentTimeMillis,
    private val debounceMs: Long = 80L
) {
    private val bindingsLock = Any()
    private val _bindings = mutableListOf<MidiTriggerBinding>()
    private val lastTriggerTimeMs = mutableMapOf<Int, Long>()
    private val ccPressedState = mutableMapOf<Int, Boolean>()

    init {
        _bindings.addAll(defaultBindings())
    }

    fun getBindings(): List<MidiTriggerBinding> = synchronized(bindingsLock) {
        _bindings.toList()
    }

    fun setBindings(newBindings: List<MidiTriggerBinding>) {
        synchronized(bindingsLock) {
            _bindings.clear()
            _bindings.addAll(newBindings)
        }
    }

    fun addBinding(binding: MidiTriggerBinding) {
        synchronized(bindingsLock) {
            _bindings.removeAll { it.id == binding.id }
            _bindings.add(binding)
        }
    }

    fun removeBinding(id: String) {
        synchronized(bindingsLock) {
            _bindings.removeAll { it.id == id }
        }
    }

    fun onMidiMessage(message: LooperMidiMessage): Boolean {
        return when (message) {
            is LooperMidiMessage.ControlChange -> handleControlChange(message)
            is LooperMidiMessage.ProgramChange -> handleProgramChange(message)
        }
    }

    private fun handleControlChange(cc: LooperMidiMessage.ControlChange): Boolean {
        val matching = synchronized(bindingsLock) {
            _bindings.filter { !it.isProgramChange && it.number == cc.controller }
        }
        if (matching.isEmpty()) return false

        val isPressed = cc.value >= 64
        val wasPressed = ccPressedState[cc.controller] ?: false
        ccPressedState[cc.controller] = isPressed

        val anyConsumed = matching.any { it.consumeMessage }

        // Only fire on rising edge (0..63 -> 64..127)
        if (!isPressed || wasPressed) {
            return anyConsumed
        }

        val now = clockMs()
        val key = ccKey(cc.controller)
        val last = lastTriggerTimeMs[key]
        if (last != null && (now - last) < debounceMs) {
            return anyConsumed
        }
        lastTriggerTimeMs[key] = now

        executeBindings(matching)
        return anyConsumed
    }

    private fun handleProgramChange(pc: LooperMidiMessage.ProgramChange): Boolean {
        val matching = synchronized(bindingsLock) {
            _bindings.filter { it.isProgramChange && it.number == pc.program }
        }
        if (matching.isEmpty()) return false

        val now = clockMs()
        val key = pcKey(pc.program)
        val last = lastTriggerTimeMs[key]
        if (last != null && (now - last) < debounceMs) {
            return matching.any { it.consumeMessage }
        }
        lastTriggerTimeMs[key] = now

        executeBindings(matching)
        return matching.any { it.consumeMessage }
    }

    private fun executeBindings(bindings: List<MidiTriggerBinding>) {
        for (binding in bindings) {
            for (step in binding.steps) {
                when (step) {
                    is MacroStep.Looper -> onLooperAction(step.action)
                    is MacroStep.PedalPreset -> pedalBridge.loadPreset(step.presetId)
                    is MacroStep.PedalSlot -> pedalBridge.selectSlot(step.slotIndex)
                    MacroStep.PedalToggleBypass -> pedalBridge.toggleBypass()
                }
            }
        }
    }

    companion object {
        private fun ccKey(controller: Int): Int = controller
        private fun pcKey(program: Int): Int = 0x10000 or program

        fun defaultBindings(): List<MidiTriggerBinding> = listOf(
            MidiTriggerBinding(
                id = "cc20_footswitch",
                label = "Footswitch (Rec/Play/Overdub)",
                isProgramChange = false,
                number = 20,
                steps = listOf(MacroStep.Looper(LooperMidiAction.FOOTSWITCH))
            ),
            MidiTriggerBinding(
                id = "cc21_stop",
                label = "Stop",
                isProgramChange = false,
                number = 21,
                steps = listOf(MacroStep.Looper(LooperMidiAction.STOP))
            ),
            MidiTriggerBinding(
                id = "cc22_undo",
                label = "Undo",
                isProgramChange = false,
                number = 22,
                steps = listOf(MacroStep.Looper(LooperMidiAction.UNDO))
            ),
            MidiTriggerBinding(
                id = "cc23_redo",
                label = "Redo",
                isProgramChange = false,
                number = 23,
                steps = listOf(MacroStep.Looper(LooperMidiAction.REDO))
            ),
            MidiTriggerBinding(
                id = "cc24_clear",
                label = "Clear",
                isProgramChange = false,
                number = 24,
                steps = listOf(MacroStep.Looper(LooperMidiAction.CLEAR))
            ),
            MidiTriggerBinding(
                id = "cc25_overdub_preset",
                label = "Overdub + Lead Preset",
                isProgramChange = false,
                number = 25,
                steps = listOf(
                    MacroStep.Looper(LooperMidiAction.OVERDUB),
                    MacroStep.PedalPreset(1)
                )
            )
        )
    }
}
