package com.opentonex.looper.audio

import com.opentonex.looper.model.DetectedAudioDevice

data class UsbAudioQuirkProfile(
    val vendorId: Int,
    val productId: Int? = null,
    val nameHint: String? = null,
    val displayName: String,
    val hasJackDetectDisconnect: Boolean = false,
    val recommendI16Fallback: Boolean = false
)

object UsbAudioQuirkProfiles {
    val KNOWN_MONITOR_PROFILES: List<UsbAudioQuirkProfile> = listOf(
        UsbAudioQuirkProfile(
            vendorId = 0x2ed6,
            productId = 0x2019,
            nameHint = "JYD",
            displayName = "JYD USB Audio",
            hasJackDetectDisconnect = true,
            recommendI16Fallback = false
        )
    )

    fun findByUsb(vendorId: Int?, productId: Int?): UsbAudioQuirkProfile? {
        if (vendorId == null) return null
        return KNOWN_MONITOR_PROFILES.firstOrNull { profile ->
            profile.vendorId == vendorId &&
                (profile.productId == null || productId == null || profile.productId == productId)
        }
    }

    fun findByDevice(device: DetectedAudioDevice): UsbAudioQuirkProfile? {
        findByUsb(device.vendorId, device.productId)?.let { return it }
        return KNOWN_MONITOR_PROFILES.firstOrNull { profile ->
            val hint = profile.nameHint
            !hint.isNullOrBlank() && device.name.contains(hint, ignoreCase = true)
        }
    }
}
