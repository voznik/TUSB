package com.opentonex.looper.audio

import android.content.Context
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
        val jydUsbAttached = usbDevices.any { it.vendorId == JYD_VENDOR_ID }

        _devices.value = matchDevices(
            inputs = inputs,
            outputs = outputs,
            tonexUsbAttached = tonexUsbAttached,
            jydUsbAttached = jydUsbAttached
        )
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

        // Fallback: if only one known audio USB VID is attached, match by name hint
        return usbDevices.firstOrNull { usb ->
            when (usb.vendorId) {
                TONEX_VENDOR_ID -> isTonexName(audioProductName)
                JYD_VENDOR_ID -> isJydName(audioProductName)
                else -> false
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
        const val JYD_VENDOR_ID = 0x2ed6
        const val JYD_PRODUCT_ID = 0x2019

        fun matchDevices(
            inputs: List<DetectedAudioDevice>,
            outputs: List<DetectedAudioDevice>,
            tonexUsbAttached: Boolean = false,
            jydUsbAttached: Boolean = false
        ): UsbAudioDevices {
            val usbInputs = inputs.filter { it.isUsb }
            val usbOutputs = outputs.filter { it.isUsb }

            val tonexInput = usbInputs.firstOrNull { isTonexDevice(it) }
                ?: if (tonexUsbAttached) usbInputs.firstOrNull { !isJydDevice(it) } else null
            val tonexOutput = usbOutputs.firstOrNull { isTonexDevice(it) }
                ?: if (tonexUsbAttached && tonexInput != null) {
                    usbOutputs.firstOrNull { it.name == tonexInput.name && !isJydDevice(it) }
                } else null
            val jydOutput = usbOutputs.firstOrNull { isJydDevice(it) }
                ?: if (jydUsbAttached) {
                    usbOutputs.firstOrNull { out ->
                        !isTonexDevice(out) && usbInputs.none { it.name == out.name }
                    }
                } else null

            return UsbAudioDevices(
                tonexInput = tonexInput,
                tonexOutput = tonexOutput,
                jydOutput = jydOutput,
                tonexUsbAttached = tonexUsbAttached,
                jydUsbAttached = jydUsbAttached
            )
        }

        private fun isTonexDevice(device: DetectedAudioDevice): Boolean {
            if (device.vendorId == TONEX_VENDOR_ID) return true
            return isTonexName(device.name)
        }

        private fun isJydDevice(device: DetectedAudioDevice): Boolean {
            if (device.vendorId == JYD_VENDOR_ID &&
                (device.productId == null || device.productId == JYD_PRODUCT_ID)
            ) {
                return true
            }
            return isJydName(device.name)
        }

        private fun isTonexName(name: String): Boolean =
            name.contains("TONEX", ignoreCase = true) ||
                name.contains("IK Multimedia", ignoreCase = true)

        private fun isJydName(name: String): Boolean =
            name.contains("JYD", ignoreCase = true)
    }
}
