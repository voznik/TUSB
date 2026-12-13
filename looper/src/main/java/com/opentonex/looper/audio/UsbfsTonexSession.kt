package com.opentonex.looper.audio

import android.content.Context
import android.hardware.usb.UsbDeviceConnection
import android.hardware.usb.UsbInterface
import android.hardware.usb.UsbManager
import android.util.Log

class UsbfsTonexSession(private val context: Context) {

    data class OpenedCapture(
        val fd: Int,
        val config: Uac2AudioConfig,
        val recordStream: Uac2StreamAltSetting
    )

    data class OpenedDuplex(
        val fd: Int,
        val config: Uac2AudioConfig,
        val recordStream: Uac2StreamAltSetting,
        val playbackStream: Uac2StreamAltSetting
    )

    private var activeConnection: UsbDeviceConnection? = null
    private var claimedAcInterface: UsbInterface? = null
    private var claimedInterface: UsbInterface? = null
    private var altZeroInterface: UsbInterface? = null
    private var claimedPlaybackInterface: UsbInterface? = null
    private var altZeroPlaybackInterface: UsbInterface? = null

    fun openRecordStream(sampleRate: Int = 44100): OpenedCapture? {
        close()

        val usbManager = context.getSystemService(Context.USB_SERVICE) as? UsbManager
        if (usbManager == null) {
            Log.w(TAG, "UsbManager unavailable")
            return null
        }

        val tonexDevice = usbManager.deviceList.values.firstOrNull {
            it.vendorId == UsbAudioDeviceFinder.TONEX_VENDOR_ID
        }
        if (tonexDevice == null) {
            Log.w(TAG, "ToneX USB device (vid=0x1963) not found in UsbManager.deviceList")
            return null
        }

        if (!usbManager.hasPermission(tonexDevice)) {
            Log.w(TAG, "USB permission not granted for ToneX device ${tonexDevice.deviceName}")
            return null
        }

        val connection = usbManager.openDevice(tonexDevice)
        if (connection == null) {
            Log.w(TAG, "UsbManager.openDevice returned null for ${tonexDevice.deviceName}")
            return null
        }

        val rawDescriptors = connection.rawDescriptors
        if (rawDescriptors == null || rawDescriptors.isEmpty()) {
            Log.w(TAG, "rawDescriptors unavailable for ${tonexDevice.deviceName}")
            connection.close()
            return null
        }

        val config = Uac2DescriptorParser.parse(rawDescriptors)
        val recordStream = config.recordStream
        Log.i(
            TAG,
            "Parsed UAC2: acIntf=${config.audioControlInterfaceId} clocks=${config.allClockSourceIds} record=$recordStream"
        )
        if (recordStream == null) {
            Log.w(TAG, "No UAC2 isochronous record stream found in descriptors")
            connection.close()
            return null
        }

        var acIntf: UsbInterface? = null
        var recordIntf: UsbInterface? = null
        var altZeroIntf: UsbInterface? = null
        for (k in 0 until tonexDevice.interfaceCount) {
            val intf = tonexDevice.getInterface(k)
            if (intf.id == config.audioControlInterfaceId && intf.alternateSetting == 0) {
                acIntf = intf
            }
            if (intf.id == recordStream.interfaceId) {
                if (intf.alternateSetting == recordStream.altSetting) {
                    recordIntf = intf
                } else if (intf.alternateSetting == 0) {
                    altZeroIntf = intf
                }
            }
        }

        if (recordIntf == null) {
            Log.w(
                TAG,
                "Matching UsbInterface not found for id=${recordStream.interfaceId} alt=${recordStream.altSetting}"
            )
            connection.close()
            return null
        }

        var claimedAc: UsbInterface? = null
        if (acIntf != null) {
            if (connection.claimInterface(acIntf, true)) {
                claimedAc = acIntf
            } else {
                Log.w(TAG, "Failed to claim AudioControl interface ${acIntf.id} (continuing)")
            }
        }

        if (!connection.claimInterface(recordIntf, true)) {
            Log.w(TAG, "Failed to claim AudioStreaming interface ${recordStream.interfaceId}")
            if (claimedAc != null) {
                runCatching { connection.releaseInterface(claimedAc) }
            }
            connection.close()
            return null
        }

        if (altZeroIntf != null) {
            val resetAlt = connection.setInterface(altZeroIntf)
            Log.i(TAG, "Reset interface ${recordStream.interfaceId} to alt 0 -> $resetAlt")
        }

        configureClockSources(connection, config, sampleRate)

        if (!connection.setInterface(recordIntf)) {
            Log.w(
                TAG,
                "Failed to set altSetting=${recordStream.altSetting} on interface ${recordStream.interfaceId}"
            )
            runCatching { connection.releaseInterface(recordIntf) }
            if (claimedAc != null) {
                runCatching { connection.releaseInterface(claimedAc) }
            }
            connection.close()
            return null
        }
        Log.i(TAG, "Set interface ${recordStream.interfaceId} altSetting=${recordStream.altSetting} OK")

        activeConnection = connection
        claimedAcInterface = claimedAc
        claimedInterface = recordIntf
        altZeroInterface = altZeroIntf

        return OpenedCapture(
            fd = connection.fileDescriptor,
            config = config,
            recordStream = recordStream
        )
    }

    fun openDuplexStreams(sampleRate: Int = 44100): OpenedDuplex? {
        close()

        val usbManager = context.getSystemService(Context.USB_SERVICE) as? UsbManager
        if (usbManager == null) {
            Log.w(TAG, "UsbManager unavailable")
            return null
        }

        val tonexDevice = usbManager.deviceList.values.firstOrNull {
            it.vendorId == UsbAudioDeviceFinder.TONEX_VENDOR_ID
        }
        if (tonexDevice == null) {
            Log.w(TAG, "ToneX USB device (vid=0x1963) not found in UsbManager.deviceList")
            return null
        }

        if (!usbManager.hasPermission(tonexDevice)) {
            Log.w(TAG, "USB permission not granted for ToneX device ${tonexDevice.deviceName}")
            return null
        }

        val connection = usbManager.openDevice(tonexDevice)
        if (connection == null) {
            Log.w(TAG, "UsbManager.openDevice returned null for ${tonexDevice.deviceName}")
            return null
        }

        val rawDescriptors = connection.rawDescriptors
        if (rawDescriptors == null || rawDescriptors.isEmpty()) {
            Log.w(TAG, "rawDescriptors unavailable for ${tonexDevice.deviceName}")
            connection.close()
            return null
        }

        val config = Uac2DescriptorParser.parse(rawDescriptors)
        val recordStream = config.recordStream
        val playbackStream = config.playbackStream
        Log.i(
            TAG,
            "Parsed UAC2 duplex: acIntf=${config.audioControlInterfaceId} clocks=${config.allClockSourceIds} record=$recordStream playback=$playbackStream"
        )
        if (recordStream == null || playbackStream == null) {
            Log.w(TAG, "Both UAC2 record and playback streams are required for duplex")
            connection.close()
            return null
        }

        var acIntf: UsbInterface? = null
        var recordIntf: UsbInterface? = null
        var altZeroRecordIntf: UsbInterface? = null
        var playbackIntf: UsbInterface? = null
        var altZeroPlaybackIntf: UsbInterface? = null

        for (k in 0 until tonexDevice.interfaceCount) {
            val intf = tonexDevice.getInterface(k)
            if (intf.id == config.audioControlInterfaceId && intf.alternateSetting == 0) {
                acIntf = intf
            }
            if (intf.id == recordStream.interfaceId) {
                if (intf.alternateSetting == recordStream.altSetting) {
                    recordIntf = intf
                } else if (intf.alternateSetting == 0) {
                    altZeroRecordIntf = intf
                }
            }
            if (intf.id == playbackStream.interfaceId) {
                if (intf.alternateSetting == playbackStream.altSetting) {
                    playbackIntf = intf
                } else if (intf.alternateSetting == 0) {
                    altZeroPlaybackIntf = intf
                }
            }
        }

        if (recordIntf == null || playbackIntf == null) {
            Log.w(
                TAG,
                "Matching UsbInterface not found: recordIntf=$recordIntf playbackIntf=$playbackIntf"
            )
            connection.close()
            return null
        }

        var claimedAc: UsbInterface? = null
        if (acIntf != null) {
            if (connection.claimInterface(acIntf, true)) {
                claimedAc = acIntf
            } else {
                Log.w(TAG, "Failed to claim AudioControl interface ${acIntf.id} (continuing)")
            }
        }

        if (!connection.claimInterface(recordIntf, true)) {
            Log.w(TAG, "Failed to claim Record AudioStreaming interface ${recordStream.interfaceId}")
            if (claimedAc != null) {
                runCatching { connection.releaseInterface(claimedAc) }
            }
            connection.close()
            return null
        }

        if (!connection.claimInterface(playbackIntf, true)) {
            Log.w(TAG, "Failed to claim Playback AudioStreaming interface ${playbackStream.interfaceId}")
            runCatching { connection.releaseInterface(recordIntf) }
            if (claimedAc != null) {
                runCatching { connection.releaseInterface(claimedAc) }
            }
            connection.close()
            return null
        }

        if (altZeroRecordIntf != null) {
            val resetAlt = connection.setInterface(altZeroRecordIntf)
            Log.i(TAG, "Reset record interface ${recordStream.interfaceId} to alt 0 -> $resetAlt")
        }
        if (altZeroPlaybackIntf != null) {
            val resetAlt = connection.setInterface(altZeroPlaybackIntf)
            Log.i(TAG, "Reset playback interface ${playbackStream.interfaceId} to alt 0 -> $resetAlt")
        }

        configureClockSources(connection, config, sampleRate)

        if (!connection.setInterface(recordIntf)) {
            Log.w(
                TAG,
                "Failed to set altSetting=${recordStream.altSetting} on record interface ${recordStream.interfaceId}"
            )
            runCatching { connection.releaseInterface(playbackIntf) }
            runCatching { connection.releaseInterface(recordIntf) }
            if (claimedAc != null) {
                runCatching { connection.releaseInterface(claimedAc) }
            }
            connection.close()
            return null
        }
        Log.i(TAG, "Set record interface ${recordStream.interfaceId} altSetting=${recordStream.altSetting} OK")

        if (!connection.setInterface(playbackIntf)) {
            Log.w(
                TAG,
                "Failed to set altSetting=${playbackStream.altSetting} on playback interface ${playbackStream.interfaceId}"
            )
            if (altZeroRecordIntf != null) {
                runCatching { connection.setInterface(altZeroRecordIntf) }
            }
            runCatching { connection.releaseInterface(playbackIntf) }
            runCatching { connection.releaseInterface(recordIntf) }
            if (claimedAc != null) {
                runCatching { connection.releaseInterface(claimedAc) }
            }
            connection.close()
            return null
        }
        Log.i(TAG, "Set playback interface ${playbackStream.interfaceId} altSetting=${playbackStream.altSetting} OK")

        activeConnection = connection
        claimedAcInterface = claimedAc
        claimedInterface = recordIntf
        altZeroInterface = altZeroRecordIntf
        claimedPlaybackInterface = playbackIntf
        altZeroPlaybackInterface = altZeroPlaybackIntf

        return OpenedDuplex(
            fd = connection.fileDescriptor,
            config = config,
            recordStream = recordStream,
            playbackStream = playbackStream
        )
    }

    private fun configureClockSources(
        connection: UsbDeviceConnection,
        config: Uac2AudioConfig,
        sampleRate: Int
    ) {
        if (config.allClockSourceIds.isEmpty() || config.audioControlInterfaceId < 0) return

        val freqBytes = byteArrayOf(
            (sampleRate and 0xFF).toByte(),
            ((sampleRate ushr 8) and 0xFF).toByte(),
            ((sampleRate ushr 16) and 0xFF).toByte(),
            ((sampleRate ushr 24) and 0xFF).toByte()
        )
        for (clockId in config.allClockSourceIds) {
            val wIndex = (clockId shl 8) or config.audioControlInterfaceId
            val setXfer = connection.controlTransfer(
                0x21,
                0x01,
                0x0100,
                wIndex,
                freqBytes,
                4,
                500
            )
            val readBack = ByteArray(4)
            val getXfer = connection.controlTransfer(
                0xA1,
                0x01,
                0x0100,
                wIndex,
                readBack,
                4,
                500
            )
            val readHz = if (getXfer == 4) {
                (readBack[0].toInt() and 0xFF) or
                    ((readBack[1].toInt() and 0xFF) shl 8) or
                    ((readBack[2].toInt() and 0xFF) shl 16) or
                    ((readBack[3].toInt() and 0xFF) shl 24)
            } else -1
            Log.i(
                TAG,
                "UAC2 clock source $clockId (AC intf ${config.audioControlInterfaceId}) SET=$setXfer GET=$getXfer (${readHz} Hz)"
            )
        }
    }

    fun close() {
        val conn = activeConnection ?: return
        val claimedAc = claimedAcInterface
        val claimed = claimedInterface
        val altZero = altZeroInterface
        val claimedPlayback = claimedPlaybackInterface
        val altZeroPlayback = altZeroPlaybackInterface

        activeConnection = null
        claimedAcInterface = null
        claimedInterface = null
        altZeroInterface = null
        claimedPlaybackInterface = null
        altZeroPlaybackInterface = null

        if (altZeroPlayback != null) {
            runCatching { conn.setInterface(altZeroPlayback) }
        }
        if (altZero != null) {
            runCatching { conn.setInterface(altZero) }
        }
        if (claimedPlayback != null) {
            runCatching { conn.releaseInterface(claimedPlayback) }
        }
        if (claimed != null) {
            runCatching { conn.releaseInterface(claimed) }
        }
        if (claimedAc != null) {
            runCatching { conn.releaseInterface(claimedAc) }
        }
        runCatching { conn.close() }
    }

    companion object {
        private const val TAG = "UsbfsTonex"
    }
}
