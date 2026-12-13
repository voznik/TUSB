package com.opentonex.looper

import com.opentonex.looper.audio.UsbAudioDeviceFinder
import com.opentonex.looper.model.DetectedAudioDevice
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class UsbAudioDeviceFinderTest {

    @Test
    fun `matches tonex and known quirk profile by explicit vid and pid`() {
        val inputs = listOf(
            DetectedAudioDevice(id = 1, name = "Built-in Mic", isUsb = false),
            DetectedAudioDevice(
                id = 10,
                name = "USB Audio",
                isUsb = true,
                vendorId = UsbAudioDeviceFinder.TONEX_VENDOR_ID,
                productId = 0x00D1
            )
        )
        val outputs = listOf(
            DetectedAudioDevice(id = 2, name = "Speaker", isUsb = false),
            DetectedAudioDevice(
                id = 11,
                name = "USB Audio",
                isUsb = true,
                vendorId = UsbAudioDeviceFinder.TONEX_VENDOR_ID,
                productId = 0x00D1
            ),
            DetectedAudioDevice(
                id = 20,
                name = "USB-Audio - USB Audio Device",
                isUsb = true,
                vendorId = 0x2ed6,
                productId = 0x2019
            )
        )

        val matched = UsbAudioDeviceFinder.matchDevices(inputs, outputs)
        assertEquals(10, matched.tonexInput?.id)
        assertEquals(11, matched.tonexOutput?.id)
        assertEquals(20, matched.monitorOutput?.id)
        assertEquals("JYD USB Audio", matched.monitorProfile?.displayName)
        assertTrue(matched.monitorProfile?.hasJackDetectDisconnect == true)
    }

    @Test
    fun `matches any unknown-brand non-tonex usb dac automatically`() {
        val inputs = listOf(
            DetectedAudioDevice(id = 30, name = "IK Multimedia TONEX ONE", isUsb = true)
        )
        val outputs = listOf(
            DetectedAudioDevice(id = 31, name = "IK Multimedia TONEX ONE", isUsb = true),
            DetectedAudioDevice(id = 42, name = "Apple USB-C to 3.5mm Headphone Jack", isUsb = true, vendorId = 0x05ac, productId = 0x110a)
        )

        val matched = UsbAudioDeviceFinder.matchDevices(
            inputs = inputs,
            outputs = outputs,
            tonexUsbAttached = true,
            externalUsbAudioAttached = true
        )
        assertEquals(30, matched.tonexInput?.id)
        assertEquals(31, matched.tonexOutput?.id)
        assertEquals(42, matched.monitorOutput?.id)
        assertNull(matched.monitorProfile)
        assertEquals(1, matched.availableMonitorOutputs.size)
        assertTrue(matched.externalUsbAudioAttached)
    }

    @Test
    fun `prefers playback-only usb dac over secondary duplex usb interface`() {
        val inputs = listOf(
            DetectedAudioDevice(id = 50, name = "Focusrite Scarlett 2i2", isUsb = true)
        )
        val outputs = listOf(
            DetectedAudioDevice(id = 51, name = "Focusrite Scarlett 2i2", isUsb = true),
            DetectedAudioDevice(id = 52, name = "Realtek USB2.0 Audio", isUsb = true)
        )

        val matched = UsbAudioDeviceFinder.matchDevices(
            inputs = inputs,
            outputs = outputs,
            tonexUsbAttached = true,
            externalUsbAudioAttached = true
        )
        assertEquals(52, matched.monitorOutput?.id)
        assertEquals(2, matched.availableMonitorOutputs.size)
    }

    @Test
    fun `ignores non-usb devices even if name matches`() {
        val inputs = listOf(
            DetectedAudioDevice(id = 60, name = "TONEX Virtual", isUsb = false)
        )
        val outputs = listOf(
            DetectedAudioDevice(id = 61, name = "JYD Speaker", isUsb = false)
        )

        val matched = UsbAudioDeviceFinder.matchDevices(inputs, outputs)
        assertNull(matched.tonexInput)
        assertNull(matched.tonexOutput)
        assertNull(matched.monitorOutput)
        assertFalse(matched.externalUsbAudioAttached)
    }
}
