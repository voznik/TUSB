package com.opentonex.looper

import com.opentonex.looper.audio.Uac2DescriptorParser
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class Uac2DescriptorParserTest {

    @Test
    fun `parses synthetic ToneX One UAC2 descriptors and ignores explicit feedback endpoint`() {
        val raw = byteArrayOf(
            // CDC Control Interface 0, Alt 0 (class 0x02, subclass 0x02) — must be ignored
            0x09, 0x04, 0x00, 0x00, 0x01, 0x02, 0x02, 0x01, 0x00,
            // CDC Data Interface 1, Alt 0 (class 0x0A) — must be ignored
            0x09, 0x04, 0x01, 0x00, 0x02, 0x0A, 0x00, 0x00, 0x00,

            // Interface 2, Alt 0: AudioControl (class=1, subClass=1, protocol=0x20)
            0x09, 0x04, 0x02, 0x00, 0x00, 0x01, 0x01, 0x20, 0x00,
            // CS_INTERFACE: CLOCK_SOURCE (subtype=0x0A, bClockID=1)
            0x08, 0x24, 0x0A, 0x01, 0x01, 0x07, 0x00, 0x00,

            // Interface 3, Alt 0: AudioStreaming IN (zero bandwidth)
            0x09, 0x04, 0x03, 0x00, 0x00, 0x01, 0x02, 0x20, 0x00,
            // Interface 3, Alt 1: AudioStreaming IN (ep 0x84, maxPacketSize=56, subslotSize=3, bitRes=24, ch=2)
            0x09, 0x04, 0x03, 0x01, 0x01, 0x01, 0x02, 0x20, 0x00,
            // CS_INTERFACE AS_GENERAL (len=16, bNrChannels at offset 10 = 2)
            0x10, 0x24, 0x01, 0x04, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x02, 0x03, 0x00, 0x00, 0x00, 0x00,
            // CS_INTERFACE FORMAT_TYPE (len=6, bSubslotSize=3, bBitResolution=24)
            0x06, 0x24, 0x02, 0x01, 0x03, 0x18,
            // ENDPOINT 0x84: Isochronous (0x01) + Async (0x04) + Data (0x00) => bmAttributes=0x05, wMaxPacketSize=56 (0x38, 0x00), bInterval=1
            0x07, 0x05, 0x84.toByte(), 0x05, 0x38, 0x00, 0x01,

            // Interface 4, Alt 0: AudioStreaming OUT (zero bandwidth)
            0x09, 0x04, 0x04, 0x00, 0x00, 0x01, 0x02, 0x20, 0x00,
            // Interface 4, Alt 1: AudioStreaming OUT (ep 0x03 + explicit feedback ep 0x83)
            0x09, 0x04, 0x04, 0x01, 0x02, 0x01, 0x02, 0x20, 0x00,
            // CS_INTERFACE AS_GENERAL (len=16, bNrChannels=2)
            0x10, 0x24, 0x01, 0x05, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x02, 0x03, 0x00, 0x00, 0x00, 0x00,
            // CS_INTERFACE FORMAT_TYPE (len=6, bSubslotSize=3, bBitResolution=24)
            0x06, 0x24, 0x02, 0x01, 0x03, 0x18,
            // ENDPOINT 0x03: Isochronous Data OUT (bmAttributes=0x05, wMaxPacketSize=56, bInterval=1)
            0x07, 0x05, 0x03, 0x05, 0x38, 0x00, 0x01,
            // ENDPOINT 0x83: Isochronous Explicit Feedback IN (bmAttributes=0x11 -> (0x11 & 0x30) == 0x10) — MUST be ignored!
            0x07, 0x05, 0x83.toByte(), 0x11, 0x04, 0x00, 0x01
        )

        val config = Uac2DescriptorParser.parse(raw)

        assertEquals(2, config.audioControlInterfaceId)
        assertEquals(1, config.clockSourceId)

        val rec = config.recordStream
        assertNotNull(rec)
        rec!!
        assertEquals(3, rec.interfaceId)
        assertEquals(1, rec.altSetting)
        assertEquals(0x84, rec.endpointAddress)
        assertEquals(56, rec.maxPacketSize)
        assertEquals(1, rec.interval)
        assertEquals(3, rec.subslotSize)
        assertEquals(24, rec.bitResolution)
        assertEquals(2, rec.channels)
        assertTrue(rec.isInput)

        val pb = config.playbackStream
        assertNotNull(pb)
        pb!!
        assertEquals(4, pb.interfaceId)
        assertEquals(1, pb.altSetting)
        assertEquals(0x03, pb.endpointAddress)
        assertEquals(56, pb.maxPacketSize)
        assertEquals(1, pb.interval)
        assertEquals(3, pb.subslotSize)
        assertEquals(24, pb.bitResolution)
        assertEquals(2, pb.channels)
        assertFalse(pb.isInput)
    }

    @Test
    fun `handles empty or truncated descriptors safely`() {
        val empty = Uac2DescriptorParser.parse(byteArrayOf())
        assertEquals(-1, empty.audioControlInterfaceId)
        assertEquals(0, empty.clockSourceId)
        assertNull(empty.recordStream)
        assertNull(empty.playbackStream)

        val truncated = Uac2DescriptorParser.parse(byteArrayOf(0x09, 0x04, 0x02))
        assertNull(truncated.recordStream)
    }
}
