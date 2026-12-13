package com.opentonex.looper.audio

data class Uac2StreamAltSetting(
    val interfaceId: Int,
    val altSetting: Int,
    val endpointAddress: Int,
    val maxPacketSize: Int,
    val interval: Int,
    val subslotSize: Int,
    val bitResolution: Int,
    val channels: Int,
    val isInput: Boolean
)

data class Uac2AudioConfig(
    val audioControlInterfaceId: Int,
    val clockSourceId: Int,
    val recordStream: Uac2StreamAltSetting?,
    val playbackStream: Uac2StreamAltSetting?,
    val allClockSourceIds: List<Int> = if (clockSourceId > 0) listOf(clockSourceId) else emptyList()
)

object Uac2DescriptorParser {
    private const val DESC_INTERFACE = 0x04
    private const val DESC_ENDPOINT = 0x05
    private const val DESC_CS_INTERFACE = 0x24

    private const val USB_CLASS_AUDIO = 1
    private const val AUDIO_SUBCLASS_CONTROL = 1
    private const val AUDIO_SUBCLASS_STREAMING = 2

    private const val UAC2_AC_CLOCK_SOURCE = 0x0A
    private const val UAC2_AS_GENERAL = 0x01
    private const val UAC2_AS_FORMAT_TYPE = 0x02

    fun parse(rawDescriptors: ByteArray): Uac2AudioConfig {
        var audioControlInterfaceId = -1
        var clockSourceId = 0
        val allClockSourceIds = mutableListOf<Int>()
        var recordStream: Uac2StreamAltSetting? = null
        var playbackStream: Uac2StreamAltSetting? = null

        var currentIntf = -1
        var currentAlt = 0
        var currentClass = 0
        var currentSubClass = 0
        var currentProtocol = 0

        var currentChannels = 2
        var currentSubslotSize = 0
        var currentBitResolution = 0

        var i = 0
        while (i + 1 < rawDescriptors.size) {
            val len = rawDescriptors[i].toInt() and 0xFF
            val type = rawDescriptors[i + 1].toInt() and 0xFF
            if (len < 2 || i + len > rawDescriptors.size) {
                break
            }

            when (type) {
                DESC_INTERFACE -> {
                    if (len >= 9) {
                        currentIntf = rawDescriptors[i + 2].toInt() and 0xFF
                        currentAlt = rawDescriptors[i + 3].toInt() and 0xFF
                        currentClass = rawDescriptors[i + 5].toInt() and 0xFF
                        currentSubClass = rawDescriptors[i + 6].toInt() and 0xFF
                        currentProtocol = rawDescriptors[i + 7].toInt() and 0xFF

                        currentChannels = 2
                        currentSubslotSize = 0
                        currentBitResolution = 0

                        if (currentClass == USB_CLASS_AUDIO && currentSubClass == AUDIO_SUBCLASS_CONTROL) {
                            audioControlInterfaceId = currentIntf
                        }
                    }
                }

                DESC_CS_INTERFACE -> {
                    if (len >= 3 && currentClass == USB_CLASS_AUDIO) {
                        val subtype = rawDescriptors[i + 2].toInt() and 0xFF
                        when (currentSubClass) {
                            AUDIO_SUBCLASS_CONTROL -> {
                                if (subtype == UAC2_AC_CLOCK_SOURCE && len >= 4) {
                                    val csId = rawDescriptors[i + 3].toInt() and 0xFF
                                    if (csId > 0) {
                                        allClockSourceIds.add(csId)
                                        if (clockSourceId == 0) {
                                            clockSourceId = csId
                                        }
                                    }
                                }
                            }

                            AUDIO_SUBCLASS_STREAMING -> {
                                when (subtype) {
                                    UAC2_AS_GENERAL -> {
                                        if (len >= 11) {
                                            val nrChannels = rawDescriptors[i + 10].toInt() and 0xFF
                                            currentChannels = if (nrChannels == 0) 2 else nrChannels
                                        }
                                    }

                                    UAC2_AS_FORMAT_TYPE -> {
                                        if (len >= 6) {
                                            currentSubslotSize = rawDescriptors[i + 4].toInt() and 0xFF
                                            currentBitResolution = rawDescriptors[i + 5].toInt() and 0xFF
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                DESC_ENDPOINT -> {
                    if (len >= 7 &&
                        currentClass == USB_CLASS_AUDIO &&
                        currentSubClass == AUDIO_SUBCLASS_STREAMING &&
                        currentAlt > 0
                    ) {
                        val epAddr = rawDescriptors[i + 2].toInt() and 0xFF
                        val bmAttributes = rawDescriptors[i + 3].toInt() and 0xFF
                        val maxPacketSize = ((rawDescriptors[i + 4].toInt() and 0xFF) or
                            ((rawDescriptors[i + 5].toInt() and 0xFF) shl 8)) and 0x07FF
                        val interval = rawDescriptors[i + 6].toInt() and 0xFF

                        val isIsochronous = (bmAttributes and 0x03) == 1
                        val isDataEndpoint = (bmAttributes and 0x30) == 0

                        if (isIsochronous && isDataEndpoint) {
                            val isInput = (epAddr and 0x80) != 0
                            val candidate = Uac2StreamAltSetting(
                                interfaceId = currentIntf,
                                altSetting = currentAlt,
                                endpointAddress = epAddr,
                                maxPacketSize = maxPacketSize,
                                interval = interval,
                                subslotSize = currentSubslotSize,
                                bitResolution = currentBitResolution,
                                channels = currentChannels,
                                isInput = isInput
                            )
                            if (isInput) {
                                if (recordStream == null || candidate.bitResolution > recordStream.bitResolution) {
                                    recordStream = candidate
                                }
                            } else {
                                if (playbackStream == null || candidate.bitResolution > playbackStream.bitResolution) {
                                    playbackStream = candidate
                                }
                            }
                        }
                    }
                }
            }

            i += len
        }

        // Keep currentProtocol referenced for completeness if needed by future UAC1/UAC2 branching
        @Suppress("UNUSED_VARIABLE")
        val unusedProtocol = currentProtocol

        return Uac2AudioConfig(
            audioControlInterfaceId = audioControlInterfaceId,
            clockSourceId = clockSourceId,
            recordStream = recordStream,
            playbackStream = playbackStream,
            allClockSourceIds = allClockSourceIds
        )
    }
}
