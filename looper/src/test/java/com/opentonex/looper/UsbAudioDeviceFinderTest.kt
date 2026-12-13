package com.opentonex.looper

import com.opentonex.looper.audio.UsbAudioDeviceFinder
import com.opentonex.looper.model.DetectedAudioDevice
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class UsbAudioDeviceFinderTest {

    @Test
    fun `matches tonex and jyd by explicit vid and pid`() {
        val inputs = listOf(
            DetectedAudioDevice(id = 1, name = "Built-in Mic", isUsb = false),
            DetectedAudioDevice(
                id = 10,
                name = "USB Audio",
                isUsb = true,
                vendorId = UsbAudioDeviceFinder.TONEX_VENDOR_ID,
                productId = 0x0068
            )
        )
        val outputs = listOf(
            DetectedAudioDevice(id = 2, name = "Speaker", isUsb = false),
            DetectedAudioDevice(
                id = 11,
                name = "USB Audio",
                isUsb = true,
                vendorId = UsbAudioDeviceFinder.TONEX_VENDOR_ID,
                productId = 0x0068
            ),
            DetectedAudioDevice(
                id = 20,
                name = "Generic Dongle",
                isUsb = true,
                vendorId = UsbAudioDeviceFinder.JYD_VENDOR_ID,
                productId = UsbAudioDeviceFinder.JYD_PRODUCT_ID
            )
        )

        val matched = UsbAudioDeviceFinder.matchDevices(inputs, outputs)
        assertEquals(10, matched.tonexInput?.id)
        assertEquals(11, matched.tonexOutput?.id)
        assertEquals(20, matched.jydOutput?.id)
    }

    @Test
    fun `falls back to product name matching when vid is unavailable`() {
        val inputs = listOf(
            DetectedAudioDevice(id = 30, name = "IK Multimedia TONEX ONE", isUsb = true)
        )
        val outputs = listOf(
            DetectedAudioDevice(id = 31, name = "TONEX ONE Output", isUsb = true),
            DetectedAudioDevice(id = 41, name = "JYD USB Audio Device", isUsb = true)
        )

        val matched = UsbAudioDeviceFinder.matchDevices(inputs, outputs)
        assertEquals(30, matched.tonexInput?.id)
        assertEquals(31, matched.tonexOutput?.id)
        assertEquals(41, matched.jydOutput?.id)
    }

    @Test
    fun `ignores non-usb devices even if name matches`() {
        val inputs = listOf(
            DetectedAudioDevice(id = 50, name = "TONEX Virtual", isUsb = false)
        )
        val outputs = listOf(
            DetectedAudioDevice(id = 51, name = "JYD Speaker", isUsb = false)
        )

        val matched = UsbAudioDeviceFinder.matchDevices(inputs, outputs)
        assertNull(matched.tonexInput)
        assertNull(matched.tonexOutput)
        assertNull(matched.jydOutput)
    }
}
