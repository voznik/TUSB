package com.opentonex.looper.audio

import android.content.Context
import android.hardware.usb.UsbConstants
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbManager
import android.media.AudioDeviceCallback
import android.media.AudioDeviceInfo
import android.media.AudioManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import com.opentonex.looper.model.DetectedAudioDevice
import com.opentonex.looper.model.UsbAudioDevices
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow

class UsbAudioDeviceFinder(context: Context) {
    private val audioManager = context.getSystemService(Context.AUDIO_SERVICE) as? AudioManager
    private val usbManager = context.getSystemService(Context.USB_SERVICE) as? UsbManager

    private val _devices = MutableStateFlow(UsbAudioDevices())
    val devices: StateFlow<UsbAudioDevices> = _devices.asStateFlow()

    private val deviceCallback = object : AudioDeviceCallback() {
        override fun onAudioDevicesAdded(addedDevices: Array<out AudioDeviceInfo>?) {
            refresh()
        }

        override fun onAudioDevicesRemoved(removedDevices: Array<out AudioDeviceInfo>?) {
            refresh()
        }
    }

    init {
        audioManager?.registerAudioDeviceCallback(deviceCallback, Handler(Looper.getMainLooper()))
        refresh()
    }

    fun refresh() {
        val manager = audioManager ?: return
        val usbDevices: Collection<UsbDevice> = usbManager?.deviceList?.values ?: emptyList()

        val allInfos = manager.getDevices(
            AudioManager.GET_DEVICES_INPUTS or AudioManager.GET_DEVICES_OUTPUTS
        )

        val inputs = mutableListOf<DetectedAudioDevice>()
        val outputs = mutableListOf<DetectedAudioDevice>()

        for (info in allInfos) {
            val isUsb = isUsbAudioType(info.type)
            val name = info.productName?.toString()?.trim().orEmpty()
            val matchedUsb = if (isUsb) findMatchingUsbDevice(info, name, usbDevices) else null

            val detected = DetectedAudioDevice(
                id = info.id,
                name = name.ifEmpty { matchedUsb?.productName.orEmpty() },
                isUsb = isUsb,
                vendorId = matchedUsb?.vendorId,
                productId = matchedUsb?.productId
            )

            if (info.isSource) {
                inputs.add(detected)
            }
            if (info.isSink) {
                outputs.add(detected)
            }
        }

        val tonexUsbAttached = usbDevices.any { it.vendorId == TONEX_VENDOR_ID }
        val attachedProfiles = usbDevices
            .filter { it.vendorId != TONEX_VENDOR_ID }
            .mapNotNull { UsbAudioQuirkProfiles.findByUsb(it.vendorId, it.productId) }
        val externalUsbAudioAttached = usbDevices.any { usb ->
            usb.vendorId != TONEX_VENDOR_ID && hasAudioInterface(usb)
        } || attachedProfiles.isNotEmpty()

        _devices.value = matchDevices(
            inputs = inputs,
            outputs = outputs,
            tonexUsbAttached = tonexUsbAttached,
            externalUsbAudioAttached = externalUsbAudioAttached,
            attachedProfiles = attachedProfiles
        )
    }

    private fun hasAudioInterface(device: UsbDevice): Boolean {
        for (i in 0 until device.interfaceCount) {
            if (device.getInterface(i).interfaceClass == UsbConstants.USB_CLASS_AUDIO) {
                return true
            }
        }
        return false
    }

    fun dumpAllDevicesSummary(): String {
        val manager = audioManager
        val audioList = manager?.getDevices(
            AudioManager.GET_DEVICES_INPUTS or AudioManager.GET_DEVICES_OUTPUTS
        )?.joinToString(" | ") { info ->
            val role = when {
                info.isSource && info.isSink -> "duplex"
                info.isSource -> "in"
                else -> "out"
            }
            val addr = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) info.address else ""
            "id=${info.id},type=${info.type},$role,name='${info.productName}',addr='$addr'"
        }.orEmpty()
        val usbList = usbManager?.deviceList?.values?.joinToString(" | ") { usb ->
            "vid=0x${usb.vendorId.toString(16)},pid=0x${usb.productId.toString(16)},name='${usb.productName}',dev='${usb.deviceName}'"
        }.orEmpty()
        return "AUDIO=[$audioList] USB=[$usbList]"
    }

    fun release() {
        audioManager?.unregisterAudioDeviceCallback(deviceCallback)
    }

    private fun findMatchingUsbDevice(
        info: AudioDeviceInfo,
        audioProductName: String,
        usbDevices: Collection<UsbDevice>
    ): UsbDevice? {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
            val address = info.address
            if (address.isNotBlank()) {
                val byName = usbDevices.firstOrNull {
                    it.deviceName.equals(address, ignoreCase = true)
                }
                if (byName != null) return byName
            }
        }

        if (audioProductName.isNotEmpty()) {
            val byProduct = usbDevices.firstOrNull { usb ->
                val usbProduct = usb.productName?.trim().orEmpty()
                val usbMfg = usb.manufacturerName?.trim().orEmpty()
                (usbProduct.isNotEmpty() && audioProductName.contains(usbProduct, ignoreCase = true)) ||
                    (usbMfg.isNotEmpty() && audioProductName.contains(usbMfg, ignoreCase = true))
            }
            if (byProduct != null) return byProduct
        }

        // Fallback: match by known VID/name hint or quirk profile
        return usbDevices.firstOrNull { usb ->
            if (usb.vendorId == TONEX_VENDOR_ID) {
                isTonexName(audioProductName)
            } else {
                val hint = UsbAudioQuirkProfiles.findByUsb(usb.vendorId, usb.productId)?.nameHint
                !hint.isNullOrBlank() && audioProductName.contains(hint, ignoreCase = true)
            }
        }
    }

    private fun isUsbAudioType(type: Int): Boolean {
        if (type == AudioDeviceInfo.TYPE_USB_DEVICE || type == AudioDeviceInfo.TYPE_USB_HEADSET) {
            return true
        }
        return Build.VERSION.SDK_INT >= Build.VERSION_CODES.S &&
            type == AudioDeviceInfo.TYPE_USB_ACCESSORY
    }

    companion object {
        const val TONEX_VENDOR_ID = 0x1963

        fun matchDevices(
            inputs: List<DetectedAudioDevice>,
            outputs: List<DetectedAudioDevice>,
            tonexUsbAttached: Boolean = false,
            externalUsbAudioAttached: Boolean = false,
            attachedProfiles: List<UsbAudioQuirkProfile> = emptyList()
        ): UsbAudioDevices {
            val usbInputs = inputs.filter { it.isUsb }
            val usbOutputs = outputs.filter { it.isUsb }

            val tonexInput = usbInputs.firstOrNull { isTonexDevice(it) }
                ?: if (tonexUsbAttached && !externalUsbAudioAttached) usbInputs.firstOrNull() else null
            val tonexOutput = usbOutputs.firstOrNull { isTonexDevice(it) }
                ?: if (tonexUsbAttached && tonexInput != null) {
                    usbOutputs.firstOrNull { it.name == tonexInput.name }
                } else null

            val availableMonitorOutputs = usbOutputs.filter { out ->
                !isTonexDevice(out) && out.id != tonexOutput?.id
            }

            val monitorOutput = availableMonitorOutputs.firstOrNull {
                UsbAudioQuirkProfiles.findByDevice(it) != null
            } ?: availableMonitorOutputs.firstOrNull { out ->
                // Prefer playback-only USB DACs (e.g., 3.5mm adapters) over secondary duplex interfaces
                usbInputs.none { it.name == out.name }
            } ?: availableMonitorOutputs.firstOrNull()

            val monitorProfile = monitorOutput?.let { UsbAudioQuirkProfiles.findByDevice(it) }
                ?: if (monitorOutput != null && attachedProfiles.size == 1) attachedProfiles.first() else null

            return UsbAudioDevices(
                tonexInput = tonexInput,
                tonexOutput = tonexOutput,
                monitorOutput = monitorOutput,
                monitorProfile = monitorProfile,
                availableMonitorOutputs = availableMonitorOutputs,
                tonexUsbAttached = tonexUsbAttached,
                externalUsbAudioAttached = externalUsbAudioAttached || monitorOutput != null
            )
        }

        private fun isTonexDevice(device: DetectedAudioDevice): Boolean {
            if (device.vendorId == TONEX_VENDOR_ID) return true
            return isTonexName(device.name)
        }

        private fun isTonexName(name: String): Boolean =
            name.contains("TONEX", ignoreCase = true) ||
                name.contains("IK Multimedia", ignoreCase = true)
    }
}
