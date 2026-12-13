package com.opentonex.looper.ui

import androidx.compose.foundation.Canvas
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import com.opentonex.looper.model.LooperState
import com.opentonex.looper.model.LooperTelemetry
import kotlin.math.PI
import kotlin.math.cos
import kotlin.math.sin

private val RecordingCoral = Color(0xFFFF4D4F)
private val OverdubbingAmber = Color(0xFFFF9F1C)
private val PlayingEmerald = Color(0xFF2EC4B6)
private val ArmedGold = Color(0xFFFFD166)
private val StoppedGray = Color(0xFF8E8E93)
private val EmptyOutline = Color(0xFF3A3A3C)

@OptIn(ExperimentalFoundationApi::class)
@Composable
fun OrbitRingCanvas(
    telemetry: LooperTelemetry,
    onFootswitch: () -> Unit,
    onStopOrClear: () -> Unit,
    modifier: Modifier = Modifier
) {
    val activeColor = stateColor(telemetry.state)
    val trackColor = MaterialTheme.colorScheme.surfaceVariant.copy(alpha = 0.5f)
    val dotInactive = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = 0.35f)
    val surfaceColor = MaterialTheme.colorScheme.surface

    val progress = if (telemetry.loopLengthSamples > 0) {
        (telemetry.playheadSample.toFloat() / telemetry.loopLengthSamples.toFloat()).coerceIn(0f, 1f)
    } else if (telemetry.state == LooperState.RECORDING) {
        1f
    } else {
        0f
    }

    Box(
        modifier = modifier.size(240.dp),
        contentAlignment = Alignment.Center
    ) {
        Canvas(modifier = Modifier.fillMaxSize()) {
            val strokeWidth = 14.dp.toPx()
            val inset = strokeWidth / 2f + 12.dp.toPx()
            val arcSize = Size(size.width - inset * 2f, size.height - inset * 2f)
            val topLeft = Offset(inset, inset)

            // Background track ring
            drawArc(
                color = trackColor,
                startAngle = -90f,
                sweepAngle = 360f,
                useCenter = false,
                topLeft = topLeft,
                size = arcSize,
                style = Stroke(width = strokeWidth, cap = StrokeCap.Round)
            )

            // State-colored progress arc
            if (telemetry.state == LooperState.EMPTY) {
                drawArc(
                    color = EmptyOutline,
                    startAngle = -90f,
                    sweepAngle = 360f,
                    useCenter = false,
                    topLeft = topLeft,
                    size = arcSize,
                    style = Stroke(width = 2.dp.toPx())
                )
            } else {
                val sweep = if (progress > 0f) progress * 360f else 360f
                drawArc(
                    color = activeColor,
                    startAngle = -90f,
                    sweepAngle = sweep,
                    useCenter = false,
                    topLeft = topLeft,
                    size = arcSize,
                    style = Stroke(width = strokeWidth, cap = StrokeCap.Round)
                )

                // Playhead indicator dot
                if (telemetry.loopLengthSamples > 0) {
                    val angleRad = ((-90f + sweep) * PI / 180.0).toFloat()
                    val radius = arcSize.width / 2f
                    val cx = center.x + radius * cos(angleRad)
                    val cy = center.y + radius * sin(angleRad)
                    drawCircle(
                        color = Color.White,
                        radius = 6.dp.toPx(),
                        center = Offset(cx, cy)
                    )
                }
            }

            // Beat marker dots around outer rim
            val beats = telemetry.beatsPerBar.coerceIn(1, 16)
            val markerRadius = size.minDimension / 2f - 4.dp.toPx()
            for (beat in 0 until beats) {
                val angleRad = ((-90.0 + (360.0 / beats) * beat) * PI / 180.0).toFloat()
                val x = center.x + markerRadius * cos(angleRad)
                val y = center.y + markerRadius * sin(angleRad)
                val isCurrent = telemetry.currentBeat % beats == beat && telemetry.state != LooperState.EMPTY
                drawCircle(
                    color = if (isCurrent) activeColor else dotInactive,
                    radius = if (isCurrent) 4.5.dp.toPx() else 2.5.dp.toPx(),
                    center = Offset(x, y)
                )
            }
        }

        // Center Footswitch button
        Box(
            modifier = Modifier
                .size(144.dp)
                .clip(CircleShape)
                .background(surfaceColor)
                .combinedClickable(
                    onClick = onFootswitch,
                    onLongClick = onStopOrClear
                )
                .padding(12.dp),
            contentAlignment = Alignment.Center
        ) {
            Column(
                horizontalAlignment = Alignment.CenterHorizontally,
                verticalArrangement = Arrangement.spacedBy(4.dp)
            ) {
                Text(
                    text = stateLabel(telemetry.state),
                    style = MaterialTheme.typography.titleMedium,
                    fontWeight = FontWeight.Bold,
                    color = activeColor
                )
                Text(
                    text = "${telemetry.activeLayerCount} / ${telemetry.recordedLayerCount} layers",
                    style = MaterialTheme.typography.labelMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant
                )
                Text(
                    text = "Tap: Switch • Hold: Stop",
                    style = MaterialTheme.typography.labelSmall,
                    textAlign = TextAlign.Center,
                    color = MaterialTheme.colorScheme.onSurfaceVariant.copy(alpha = 0.7f)
                )
            }
        }
    }
}

private fun stateColor(state: LooperState): Color = when (state) {
    LooperState.EMPTY -> EmptyOutline
    LooperState.ARMED -> ArmedGold
    LooperState.RECORDING -> RecordingCoral
    LooperState.PLAYING -> PlayingEmerald
    LooperState.OVERDUBBING -> OverdubbingAmber
    LooperState.STOPPED -> StoppedGray
}

private fun stateLabel(state: LooperState): String = when (state) {
    LooperState.EMPTY -> "EMPTY"
    LooperState.ARMED -> "ARMED"
    LooperState.RECORDING -> "REC"
    LooperState.PLAYING -> "PLAY"
    LooperState.OVERDUBBING -> "OVERDUB"
    LooperState.STOPPED -> "STOPPED"
}
