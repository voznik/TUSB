package com.opentonex.looper.ui

import android.Manifest
import android.app.Activity
import android.content.pm.PackageManager
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.Redo
import androidx.compose.material.icons.automirrored.filled.Undo
import androidx.compose.material.icons.filled.ExpandLess
import androidx.compose.material.icons.filled.ExpandMore
import androidx.compose.material.icons.filled.FiberManualRecord
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Save
import androidx.compose.material.icons.filled.Stop
import androidx.compose.material3.Badge
import androidx.compose.material3.BadgedBox
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Card
import androidx.compose.material3.FilledTonalButton
import androidx.compose.material3.FilterChip
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Slider
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.core.app.ActivityCompat
import androidx.core.content.ContextCompat
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.opentonex.looper.controller.LooperController
import com.opentonex.looper.midi.LooperMidiAction
import com.opentonex.looper.midi.MacroStep
import com.opentonex.looper.midi.MidiTriggerBinding
import com.opentonex.looper.model.LoopMode
import com.opentonex.looper.model.LooperState
import com.opentonex.looper.model.RoutingMode
import java.io.File
import java.util.Locale
import kotlin.math.roundToInt

private const val SAMPLE_MACRO_ID = "cc26_overdub_preset1"

@Composable
fun LooperScreen(
    controller: LooperController,
    onExportDirectory: () -> File,
    modifier: Modifier = Modifier,
    directMonitorEnabled: Boolean = true,
    onDirectMonitorChange: ((Boolean) -> Unit)? = null,
    onRequestMicPermission: (() -> Unit)? = null
) {
    val uiState by controller.uiState.collectAsStateWithLifecycle()
    val context = LocalContext.current

    var diagnosticsExpanded by remember { mutableStateOf(false) }
    var metronomeGain by remember { mutableFloatStateOf(0.8f) }

    Column(
        modifier = modifier
            .fillMaxSize()
            .verticalScroll(rememberScrollState())
            .padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp)
    ) {
        // 1. Audio Engine Header
        Card(modifier = Modifier.fillMaxWidth()) {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(14.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.SpaceBetween
            ) {
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        text = "Audio Engine",
                        style = MaterialTheme.typography.titleMedium,
                        fontWeight = FontWeight.SemiBold
                    )
                    val modeShort = when (uiState.routingMode) {
                        RoutingMode.MODE_A_DIRECT_RETURN -> "Mode A"
                        RoutingMode.MODE_B_ADAPTER_PASSTHROUGH -> "Mode B"
                    }
                    val engineStatusText = when {
                        uiState.diagnostics.isDisconnected -> "Disconnected — ${uiState.statusMessage}"
                        uiState.engineRunning -> "Active • $modeShort • ${uiState.diagnostics.sampleRate} Hz"
                        else -> "Stopped"
                    }
                    Text(
                        text = engineStatusText,
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                }
                Button(
                    onClick = {
                        if (uiState.engineRunning) {
                            controller.stopEngine()
                        } else {
                            val hasMic = ContextCompat.checkSelfPermission(
                                context,
                                Manifest.permission.RECORD_AUDIO
                            ) == PackageManager.PERMISSION_GRANTED
                            if (hasMic) {
                                controller.startEngine()
                            } else if (onRequestMicPermission != null) {
                                onRequestMicPermission()
                            } else {
                                (context as? Activity)?.let { activity ->
                                    ActivityCompat.requestPermissions(
                                        activity,
                                        arrayOf(Manifest.permission.RECORD_AUDIO),
                                        1001
                                    )
                                }
                            }
                        }
                    },
                    colors = if (uiState.engineRunning) {
                        ButtonDefaults.buttonColors(containerColor = MaterialTheme.colorScheme.error)
                    } else {
                        ButtonDefaults.buttonColors()
                    }
                ) {
                    Text(if (uiState.engineRunning) "Stop Engine" else "Start Engine")
                }
            }
        }

        // 2. Orbit Ring + L/R Input & Output Peak Meters
        Card(modifier = Modifier.fillMaxWidth()) {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(16.dp),
                horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.spacedBy(12.dp)
            ) {
                OrbitRingCanvas(
                    telemetry = uiState.telemetry,
                    onFootswitch = controller::footswitchPress,
                    onStopOrClear = {
                        if (uiState.telemetry.state == LooperState.STOPPED) {
                            controller.clear()
                        } else {
                            controller.stop()
                        }
                    }
                )

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(12.dp)
                ) {
                    Column(
                        modifier = Modifier.weight(1f),
                        verticalArrangement = Arrangement.spacedBy(4.dp)
                    ) {
                        PeakMeterRow("In L", uiState.telemetry.inputPeakL)
                        PeakMeterRow("In R", uiState.telemetry.inputPeakR)
                    }
                    Column(
                        modifier = Modifier.weight(1f),
                        verticalArrangement = Arrangement.spacedBy(4.dp)
                    ) {
                        PeakMeterRow("Out L", uiState.telemetry.outputPeakL)
                        PeakMeterRow("Out R", uiState.telemetry.outputPeakR)
                    }
                }
            }
        }

        // 4. Transport Bar
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(6.dp)
        ) {
            val state = uiState.telemetry.state
            val isRecOrOverdub = state == LooperState.RECORDING || state == LooperState.OVERDUBBING
            val btnPadding = PaddingValues(horizontal = 4.dp, vertical = 6.dp)
            FilledTonalButton(
                onClick = {
                    if (state == LooperState.EMPTY || state == LooperState.STOPPED) {
                        controller.record()
                    } else {
                        controller.overdub()
                    }
                },
                modifier = Modifier.weight(1f),
                contentPadding = btnPadding,
                colors = if (isRecOrOverdub) {
                    ButtonDefaults.filledTonalButtonColors(containerColor = Color(0xFFFF4D4F).copy(alpha = 0.25f))
                } else {
                    ButtonDefaults.filledTonalButtonColors()
                }
            ) {
                Column(horizontalAlignment = Alignment.CenterHorizontally) {
                    Icon(Icons.Filled.FiberManualRecord, contentDescription = "Rec / Overdub", modifier = Modifier.size(18.dp))
                    Text(
                        if (state == LooperState.EMPTY || state == LooperState.STOPPED) "Rec" else "Dub",
                        style = MaterialTheme.typography.labelSmall,
                        maxLines = 1
                    )
                }
            }

            val isPlaying = state == LooperState.PLAYING || state == LooperState.OVERDUBBING
            FilledTonalButton(
                onClick = { if (isPlaying) controller.stop() else controller.play() },
                modifier = Modifier.weight(1f),
                contentPadding = btnPadding
            ) {
                Column(horizontalAlignment = Alignment.CenterHorizontally) {
                    Icon(
                        if (isPlaying) Icons.Filled.Stop else Icons.Filled.PlayArrow,
                        contentDescription = if (isPlaying) "Stop" else "Play",
                        modifier = Modifier.size(18.dp)
                    )
                    Text(
                        if (isPlaying) "Stop" else "Play",
                        style = MaterialTheme.typography.labelSmall,
                        maxLines = 1
                    )
                }
            }

            OutlinedButton(
                onClick = controller::undo,
                modifier = Modifier.weight(1f),
                contentPadding = btnPadding
            ) {
                Column(horizontalAlignment = Alignment.CenterHorizontally) {
                    Icon(Icons.AutoMirrored.Filled.Undo, contentDescription = "Undo", modifier = Modifier.size(18.dp))
                    Text(
                        "Undo ${uiState.telemetry.activeLayerCount}/${uiState.telemetry.recordedLayerCount}",
                        style = MaterialTheme.typography.labelSmall,
                        maxLines = 1
                    )
                }
            }

            OutlinedButton(
                onClick = controller::redo,
                modifier = Modifier.weight(0.9f),
                contentPadding = btnPadding
            ) {
                Column(horizontalAlignment = Alignment.CenterHorizontally) {
                    Icon(Icons.AutoMirrored.Filled.Redo, contentDescription = "Redo", modifier = Modifier.size(18.dp))
                    Text("Redo", style = MaterialTheme.typography.labelSmall, maxLines = 1)
                }
            }

            OutlinedButton(
                onClick = controller::clear,
                modifier = Modifier.weight(0.9f),
                contentPadding = btnPadding
            ) {
                Text("Clear", style = MaterialTheme.typography.labelSmall, maxLines = 1)
            }
        }

        // 5. 8-Layer Strip
        Card(modifier = Modifier.fillMaxWidth()) {
            Column(
                modifier = Modifier.padding(12.dp),
                verticalArrangement = Arrangement.spacedBy(8.dp)
            ) {
                Text(
                    text = "Layers (${uiState.telemetry.activeLayerCount}/${uiState.telemetry.recordedLayerCount})",
                    style = MaterialTheme.typography.labelLarge
                )
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(6.dp)
                ) {
                    val active = uiState.telemetry.activeLayerCount
                    val recorded = uiState.telemetry.recordedLayerCount
                    for (i in 0 until uiState.telemetry.maxLayers) {
                        val bg = when {
                            i < active -> MaterialTheme.colorScheme.primary
                            i < recorded -> MaterialTheme.colorScheme.tertiary.copy(alpha = 0.45f)
                            else -> MaterialTheme.colorScheme.surfaceVariant
                        }
                        val fg = when {
                            i < active -> MaterialTheme.colorScheme.onPrimary
                            else -> MaterialTheme.colorScheme.onSurfaceVariant
                        }
                        Box(
                            modifier = Modifier
                                .weight(1f)
                                .height(28.dp)
                                .clip(RoundedCornerShape(8.dp))
                                .background(bg),
                            contentAlignment = Alignment.Center
                        ) {
                            Text(
                                text = "${i + 1}",
                                style = MaterialTheme.typography.labelSmall,
                                color = fg,
                                fontWeight = FontWeight.Bold
                            )
                        }
                    }
                }
            }
        }

        // 6. Mode & Clock Card
        Card(modifier = Modifier.fillMaxWidth()) {
            Column(
                modifier = Modifier.padding(14.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                Text(
                    text = "Mode & Clock",
                    style = MaterialTheme.typography.titleSmall,
                    fontWeight = FontWeight.SemiBold
                )

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    LoopMode.entries.forEach { mode ->
                        val label = when (mode) {
                            LoopMode.CLASSIC -> "Classic"
                            LoopMode.BARS -> "Bars"
                            LoopMode.DYNAMIC -> "Dynamic"
                        }
                        FilterChip(
                            selected = uiState.telemetry.mode == mode,
                            onClick = { controller.setLoopMode(mode) },
                            label = { Text(label) },
                            modifier = Modifier.weight(1f)
                        )
                    }
                }

                if (uiState.telemetry.mode == LoopMode.BARS) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.SpaceBetween
                    ) {
                        Text("Loop Bars: ${uiState.bars}", style = MaterialTheme.typography.bodyMedium)
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            OutlinedButton(onClick = { controller.setBars(uiState.bars - 1) }) { Text("-") }
                            OutlinedButton(onClick = { controller.setBars(uiState.bars + 1) }) { Text("+") }
                        }
                    }
                }

                // Master BPM
                val currentBpm = uiState.telemetry.bpm.roundToInt().coerceIn(40, 240)
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceBetween
                ) {
                    Column {
                        Text("Master BPM: $currentBpm", style = MaterialTheme.typography.bodyMedium)
                        Text(
                            text = if (uiState.bpmSyncedWithPedal) "Synced with ToneX One" else "Independent",
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant
                        )
                    }
                    Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                        OutlinedButton(onClick = { controller.setBpm((currentBpm - 1).toFloat()) }) { Text("-") }
                        OutlinedButton(onClick = { controller.setBpm((currentBpm + 1).toFloat()) }) { Text("+") }
                    }
                }
                Slider(
                    value = currentBpm.toFloat(),
                    onValueChange = { controller.setBpm(it) },
                    valueRange = 40f..240f
                )

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceBetween
                ) {
                    Text("Sync BPM with ToneX One", style = MaterialTheme.typography.bodyMedium)
                    Switch(
                        checked = uiState.bpmSyncedWithPedal,
                        onCheckedChange = controller::setBpmSyncedWithPedal
                    )
                }

                HorizontalDivider()

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceBetween
                ) {
                    Text("Metronome", style = MaterialTheme.typography.bodyMedium)
                    Switch(
                        checked = uiState.telemetry.metronomeEnabled,
                        onCheckedChange = controller::setMetronomeEnabled
                    )
                }

                Text(
                    text = "Metronome Gain: ${(metronomeGain * 100).roundToInt()}%",
                    style = MaterialTheme.typography.bodySmall
                )
                Slider(
                    value = metronomeGain,
                    onValueChange = { metronomeGain = it },
                    valueRange = 0f..1f
                )
            }
        }

        // 7. Routing & Hardware Card
        Card(modifier = Modifier.fillMaxWidth()) {
            Column(
                modifier = Modifier.padding(14.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                Text(
                    text = "Routing & Hardware",
                    style = MaterialTheme.typography.titleSmall,
                    fontWeight = FontWeight.SemiBold
                )

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(8.dp)
                ) {
                    FilterChip(
                        selected = uiState.routingMode == RoutingMode.MODE_A_DIRECT_RETURN,
                        onClick = { controller.setRoutingMode(RoutingMode.MODE_A_DIRECT_RETURN) },
                        label = { Text("Mode A (Direct Return)", maxLines = 1, overflow = TextOverflow.Ellipsis) },
                        modifier = Modifier.weight(1f)
                    )
                    FilterChip(
                        selected = uiState.routingMode == RoutingMode.MODE_B_ADAPTER_PASSTHROUGH,
                        onClick = { controller.setRoutingMode(RoutingMode.MODE_B_ADAPTER_PASSTHROUGH) },
                        label = { Text("Mode B (USB Monitor)", maxLines = 1, overflow = TextOverflow.Ellipsis) },
                        modifier = Modifier.weight(1f)
                    )
                }

                val devices = uiState.detectedDevices
                Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
                    Text(
                        text = "ToneX In: ${devices.tonexInput?.name ?: "Not detected"}",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                    Text(
                        text = "ToneX Out: ${devices.tonexOutput?.name ?: "Not detected"}",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                    val monitorLabel = buildString {
                        append(devices.monitorOutput?.name?.ifBlank { "USB Audio" } ?: "Not detected")
                        devices.monitorProfile?.let { append(" [${it.displayName}]") }
                    }
                    Text(
                        text = "Monitor Out: $monitorLabel",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                    Text(
                        text = "USB Bus: ToneX=${devices.tonexUsbAttached}, ExtAudio=${devices.externalUsbAudioAttached}",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                }

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceBetween
                ) {
                    Text("Direct Monitoring (ToneX)", style = MaterialTheme.typography.bodyMedium)
                    Switch(
                        checked = directMonitorEnabled,
                        onCheckedChange = { enabled -> onDirectMonitorChange?.invoke(enabled) },
                        enabled = onDirectMonitorChange != null
                    )
                }

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceBetween
                ) {
                    Text("I16 (Altset 1) Single-TT Fallback", style = MaterialTheme.typography.bodyMedium)
                    Switch(
                        checked = uiState.useI16Fallback,
                        onCheckedChange = controller::setUseI16Fallback
                    )
                }

                val currentLatencySamples = when (uiState.routingMode) {
                    RoutingMode.MODE_A_DIRECT_RETURN -> uiState.overdubLatencySamplesModeA
                    RoutingMode.MODE_B_ADAPTER_PASSTHROUGH -> uiState.overdubLatencySamplesModeB
                }
                Text(
                    text = "Overdub Latency Compensation: $currentLatencySamples samples",
                    style = MaterialTheme.typography.bodySmall
                )
                Slider(
                    value = currentLatencySamples.toFloat().coerceIn(0f, 2048f),
                    onValueChange = {
                        controller.setOverdubLatencySamples(uiState.routingMode, it.roundToInt())
                    },
                    valueRange = 0f..2048f
                )

                HorizontalDivider()

                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .clickable { diagnosticsExpanded = !diagnosticsExpanded }
                        .padding(vertical = 4.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceBetween
                ) {
                    Text(
                        text = "Live Diagnostics",
                        style = MaterialTheme.typography.titleSmall,
                        fontWeight = FontWeight.Medium
                    )
                    Icon(
                        if (diagnosticsExpanded) Icons.Filled.ExpandLess else Icons.Filled.ExpandMore,
                        contentDescription = "Toggle Diagnostics"
                    )
                }

                AnimatedVisibility(visible = diagnosticsExpanded) {
                    val d = uiState.diagnostics
                    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                        DiagnosticLine("Actual Input Dev ID", d.actualInputDeviceId.toString())
                        DiagnosticLine("Actual Output Dev ID", d.actualOutputDeviceId.toString())
                        DiagnosticLine("Output XRuns", d.outputXRuns.toString())
                        DiagnosticLine("Input XRuns", d.inputXRuns.toString())
                        DiagnosticLine("Drift Underruns", d.driftUnderruns.toString())
                        DiagnosticLine("Drift Overruns", d.driftOverruns.toString())
                        DiagnosticLine("Frames / Burst", d.framesPerBurst.toString())
                        DiagnosticLine("Sample Rate", "${d.sampleRate} Hz")
                        DiagnosticLine("Est. Latency", String.format(Locale.US, "%.2f ms", d.estimatedLatencyMs))
                        DiagnosticLine("Drift Ratio", String.format(Locale.US, "%.5f", d.driftRatio))
                        DiagnosticLine("I16 Output", d.isI16Output.toString())
                        DiagnosticLine("Disconnected", d.isDisconnected.toString())
                        DiagnosticLine("USBFS Frames", d.usbfsFramesCaptured.toString())
                        DiagnosticLine("USBFS Played Frames", d.usbfsFramesPlayed.toString())
                        DiagnosticLine("USBFS Pkt Errors", d.usbfsPacketsError.toString())
                        DiagnosticLine("USBFS Last Errno", d.usbfsLastErrno.toString())
                    }
                }
            }
        }

        // 8. Export & MIDI Macros Card
        Card(modifier = Modifier.fillMaxWidth()) {
            Column(
                modifier = Modifier.padding(14.dp),
                verticalArrangement = Arrangement.spacedBy(10.dp)
            ) {
                Text(
                    text = "Export & MIDI Macros",
                    style = MaterialTheme.typography.titleSmall,
                    fontWeight = FontWeight.SemiBold
                )

                Button(
                    onClick = { controller.exportWav(onExportDirectory()) },
                    modifier = Modifier.fillMaxWidth()
                ) {
                    Icon(Icons.Filled.Save, contentDescription = null, modifier = Modifier.size(18.dp))
                    Spacer(Modifier.width(8.dp))
                    Text("Export 24-bit WAV")
                }

                uiState.lastExportPath?.let { path ->
                    Text(
                        text = "Last export: $path",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant
                    )
                }

                HorizontalDivider()

                val hasSampleMacro = uiState.bindings.any { it.id == SAMPLE_MACRO_ID }
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceBetween
                ) {
                    Text("Active MIDI Triggers (${uiState.bindings.size})", style = MaterialTheme.typography.bodyMedium)
                    OutlinedButton(
                        onClick = {
                            val next = if (hasSampleMacro) {
                                uiState.bindings.filterNot { it.id == SAMPLE_MACRO_ID }
                            } else {
                                uiState.bindings + MidiTriggerBinding(
                                    id = SAMPLE_MACRO_ID,
                                    label = "CC 26 -> Overdub + Preset 1",
                                    isProgramChange = false,
                                    number = 26,
                                    steps = listOf(
                                        MacroStep.Looper(LooperMidiAction.OVERDUB),
                                        MacroStep.PedalPreset(0)
                                    )
                                )
                            }
                            controller.updateBindings(next)
                        }
                    ) {
                        Text(if (hasSampleMacro) "Remove CC 26 Macro" else "Add CC 26 Macro")
                    }
                }

                Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    uiState.bindings.forEach { binding ->
                        val trigger = if (binding.isProgramChange) "PC ${binding.number}" else "CC ${binding.number}"
                        Text(
                            text = "• $trigger — ${binding.label}",
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun PeakMeterRow(label: String, peak: Float) {
    val clamped = peak.coerceIn(0f, 1f)
    Row(
        modifier = Modifier.fillMaxWidth(),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(8.dp)
    ) {
        Text(
            text = label,
            style = MaterialTheme.typography.labelSmall,
            modifier = Modifier.width(36.dp)
        )
        LinearProgressIndicator(
            progress = { clamped },
            modifier = Modifier
                .weight(1f)
                .height(6.dp)
                .clip(RoundedCornerShape(3.dp)),
            color = when {
                clamped > 0.9f -> Color(0xFFFF4D4F)
                clamped > 0.7f -> Color(0xFFFF9F1C)
                else -> Color(0xFF2EC4B6)
            }
        )
    }
}

@Composable
private fun DiagnosticLine(label: String, value: String) {
    Row(
        modifier = Modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.SpaceBetween
    ) {
        Text(
            text = label,
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant
        )
        Text(
            text = value,
            style = MaterialTheme.typography.bodySmall,
            fontWeight = FontWeight.Medium
        )
    }
}
