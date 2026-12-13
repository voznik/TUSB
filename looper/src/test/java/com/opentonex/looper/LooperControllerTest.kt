package com.opentonex.looper

import com.opentonex.looper.audio.DisconnectListener
import com.opentonex.looper.audio.LooperNativeApi
import com.opentonex.looper.bridge.PedalLooperBridge
import com.opentonex.looper.controller.LooperController
import com.opentonex.looper.model.AudioDiagnostics
import com.opentonex.looper.model.CommandType
import com.opentonex.looper.model.DetectedAudioDevice
import com.opentonex.looper.model.LooperTelemetry
import com.opentonex.looper.model.RoutingMode
import com.opentonex.looper.model.UsbAudioDevices
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.test.StandardTestDispatcher
import kotlinx.coroutines.test.TestScope
import kotlinx.coroutines.test.advanceUntilIdle
import kotlinx.coroutines.test.runCurrent
import kotlinx.coroutines.test.runTest
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

@OptIn(ExperimentalCoroutinesApi::class)
class LooperControllerTest {

    private data class RecordedCommand(
        val handle: Long,
        val type: CommandType,
        val intArg: Int,
        val floatArg: Float
    )

    private data class StartCall(
        val handle: Long,
        val mode: RoutingMode,
        val inputDeviceId: Int,
        val outputDeviceId: Int,
        val useI16Fallback: Boolean
    )

    private class FakeNativeApi : LooperNativeApi {
        var nextHandle = 100L
        var destroyedHandles = mutableListOf<Long>()
        var stopCount = 0
        val startCalls = mutableListOf<StartCall>()
        val commands = mutableListOf<RecordedCommand>()
        var disconnectListener: DisconnectListener? = null
        var startReturnCode = 0

        override fun create(): Long = nextHandle++

        override fun destroy(handle: Long) {
            destroyedHandles.add(handle)
        }

        override fun prepare(
            handle: Long,
            sampleRate: Double,
            maxBlockSize: Int,
            maxLayers: Int,
            maxLoopSeconds: Float
        ) = Unit

        override fun startAudio(
            handle: Long,
            routingMode: RoutingMode,
            inputDeviceId: Int,
            outputDeviceId: Int,
            useI16Fallback: Boolean
        ): Int {
            startCalls.add(StartCall(handle, routingMode, inputDeviceId, outputDeviceId, useI16Fallback))
            return startReturnCode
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
        ): Int = startReturnCode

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
        ): Int = startReturnCode

        override fun stopAudio(handle: Long) {
            stopCount++
        }

        override fun sendCommand(
            handle: Long,
            commandType: CommandType,
            intArg: Int,
            floatArg: Float
        ): Boolean {
            commands.add(RecordedCommand(handle, commandType, intArg, floatArg))
            return true
        }

        override fun pollTelemetry(handle: Long): LooperTelemetry = LooperTelemetry()
        override fun pollDiagnostics(handle: Long): AudioDiagnostics = AudioDiagnostics()
        override fun exportWav(handle: Long, filePath: String): String? = null
        override fun setDisconnectListener(handle: Long, listener: DisconnectListener?) {
            disconnectListener = listener
        }
    }

    private class FakePedalBridge : PedalLooperBridge {
        val mutableBpm = MutableStateFlow(120)
        override val pedalBpm: StateFlow<Int> = mutableBpm
        override val pedalConnected: StateFlow<Boolean> = MutableStateFlow(true)
        val mutableDirectMonitor = MutableStateFlow(false)
        override val directMonitorEnabled: StateFlow<Boolean> = mutableDirectMonitor

        override fun setPedalBpm(bpm: Int) {
            mutableBpm.value = bpm
        }

        override fun setDirectMonitor(enabled: Boolean) {
            mutableDirectMonitor.value = enabled
        }

        override fun selectSlot(slotIndex: Int) = Unit
        override fun loadPreset(presetId: Int) = Unit
        override fun toggleBypass() = Unit
    }

    private val sampleDevices = UsbAudioDevices(
        tonexInput = DetectedAudioDevice(id = 11, name = "TONEX ONE", isUsb = true, vendorId = 0x1963),
        tonexOutput = DetectedAudioDevice(id = 12, name = "TONEX ONE", isUsb = true, vendorId = 0x1963),
        monitorOutput = DetectedAudioDevice(id = 22, name = "JYD USB Audio Device", isUsb = true, vendorId = 0x2ed6, productId = 0x2019)
    )

    @Test
    fun `mode A enforces direct monitor enabled on pedal and input monitor disabled in engine`() {
        val dispatcher = StandardTestDispatcher()
        val testScope = TestScope(dispatcher)
        val nativeApi = FakeNativeApi()
        val pedalBridge = FakePedalBridge()
        val controller = LooperController(
            nativeApi = nativeApi,
            pedalBridge = pedalBridge,
            scope = testScope
        )
        controller.updateDetectedDevices(sampleDevices)

        assertTrue(controller.startEngine())
        assertTrue(pedalBridge.directMonitorEnabled.value)
        assertTrue(
            nativeApi.commands.any {
                it.type == CommandType.SET_INPUT_MONITOR_ENABLED && it.intArg == 0
            }
        )
        assertEquals(11, nativeApi.startCalls.last().inputDeviceId)
        assertEquals(12, nativeApi.startCalls.last().outputDeviceId)

        controller.release()
    }

    @Test
    fun `switching mode A to mode B preserves native handle and binds jyd output`() {
        val dispatcher = StandardTestDispatcher()
        val testScope = TestScope(dispatcher)
        val nativeApi = FakeNativeApi()
        val pedalBridge = FakePedalBridge()
        val controller = LooperController(
            nativeApi = nativeApi,
            pedalBridge = pedalBridge,
            scope = testScope
        )
        controller.updateDetectedDevices(sampleDevices)
        controller.startEngine()

        val initialHandle = nativeApi.startCalls.first().handle
        controller.setRoutingMode(RoutingMode.MODE_B_ADAPTER_PASSTHROUGH)

        assertTrue(nativeApi.destroyedHandles.isEmpty())
        assertEquals(1, nativeApi.stopCount)
        assertEquals(2, nativeApi.startCalls.size)
        val secondStart = nativeApi.startCalls.last()
        assertEquals(initialHandle, secondStart.handle)
        assertEquals(RoutingMode.MODE_B_ADAPTER_PASSTHROUGH, secondStart.mode)
        assertEquals(22, secondStart.outputDeviceId)
        assertTrue(
            nativeApi.commands.any {
                it.type == CommandType.SET_INPUT_MONITOR_ENABLED && it.intArg == 1
            }
        )

        controller.release()
    }

    @Test
    fun `hot unplug stops streams without destroying handle and falls back from mode B to mode A`() {
        val dispatcher = StandardTestDispatcher()
        val testScope = TestScope(dispatcher)
        val nativeApi = FakeNativeApi()
        val pedalBridge = FakePedalBridge()
        val controller = LooperController(
            nativeApi = nativeApi,
            pedalBridge = pedalBridge,
            scope = testScope
        )
        controller.updateDetectedDevices(sampleDevices)
        controller.setRoutingMode(RoutingMode.MODE_B_ADAPTER_PASSTHROUGH)
        controller.startEngine()

        assertTrue(controller.uiState.value.engineRunning)

        nativeApi.disconnectListener?.onAudioDisconnected(-899)

        assertFalse(controller.uiState.value.engineRunning)
        assertEquals(RoutingMode.MODE_A_DIRECT_RETURN, controller.uiState.value.routingMode)
        assertTrue(nativeApi.destroyedHandles.isEmpty())
        assertTrue(nativeApi.stopCount >= 1)

        controller.release()
    }

    @Test
    fun `bidirectional bpm sync updates engine from pedal and pedal from controller`() = runTest {
        val nativeApi = FakeNativeApi()
        val pedalBridge = FakePedalBridge()
        val controller = LooperController(
            nativeApi = nativeApi,
            pedalBridge = pedalBridge,
            scope = backgroundScope
        )

        runCurrent()
        pedalBridge.mutableBpm.value = 138
        runCurrent()

        assertTrue(
            nativeApi.commands.any {
                it.type == CommandType.SET_BPM && it.floatArg == 138f
            }
        )

        controller.setBpm(104f)
        assertEquals(104, pedalBridge.pedalBpm.value)
        assertTrue(
            nativeApi.commands.any {
                it.type == CommandType.SET_BPM && it.floatArg == 104f
            }
        )

        controller.release()
        advanceUntilIdle()
    }

    @Test
    fun `per mode overdub latency compensation dispatches active mode value`() {
        val dispatcher = StandardTestDispatcher()
        val testScope = TestScope(dispatcher)
        val nativeApi = FakeNativeApi()
        val pedalBridge = FakePedalBridge()
        val controller = LooperController(
            nativeApi = nativeApi,
            pedalBridge = pedalBridge,
            scope = testScope
        )

        controller.setOverdubLatencySamples(RoutingMode.MODE_A_DIRECT_RETURN, 256)
        controller.setOverdubLatencySamples(RoutingMode.MODE_B_ADAPTER_PASSTHROUGH, 640)

        assertTrue(
            nativeApi.commands.any {
                it.type == CommandType.SET_OVERDUB_LATENCY_SAMPLES && it.intArg == 256
            }
        )

        controller.setRoutingMode(RoutingMode.MODE_B_ADAPTER_PASSTHROUGH)
        assertTrue(
            nativeApi.commands.any {
                it.type == CommandType.SET_OVERDUB_LATENCY_SAMPLES && it.intArg == 640
            }
        )

        controller.release()
    }
}
