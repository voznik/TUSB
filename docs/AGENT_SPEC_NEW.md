# AGENT_SPEC.md — TUSB + Orbit Looper Integration (Approach 1)
**Version:** v5 (Final Hardware-Locked)
**Host App:** TUSB (`acf1210/TUSB` — Kotlin + Jetpack Compose + Gradle)
**DSP Source:** Orbit Looper (`dev-dhg/orbit-looper` — C++ looper & metronome engine, stripped of JUCE 8)
**Target Firmware Scope:** IK Multimedia Stock TONEX ONE Firmware ONLY (protocol-incompatible with OpenRig bare-metal firmware).

## 1. Architectural Mandate & Hard Constraints
1. **Zero-JUCE Boundary:** Strip all `#include <JuceHeader.h>` and JUCE module dependencies from extracted C++ DSP (`looper-core`). Replace `juce::AudioBuffer` with `float*` / `std::span`, `SmoothedValue` with minimal C++17 linear/exponential ramp, and WAV I/O with `dr_wav` (single-header, public domain/MIT-0). Prevents JUCE 8 AGPLv3/commercial license contamination.
2. **Real-Time Audio Thread Rules (`oboe::AudioStreamDataCallback::onAudioReady`):**
   - Strictly FORBIDDEN: heap allocation (`new`, `malloc`, `std::vector::push_back`), mutexes/locks, disk I/O, logging, or JNI calls.
   - Strictly REQUIRED: pre-allocated audio buffers, `std::atomic` state/parameters, lock-free SPSC ring buffers for Kotlin↔C++ commands, audio pass-through, and metering.
3. **Upstream TUSB Isolation:** All looper C++/Oboe/JNI/Compose code lives in an isolated Gradle module `:looper`. Integration into `:app` is restricted to a thin adapter interface (MIDI events, global BPM state, navigation tab, and USB Direct Monitoring toggle) to keep upstream TUSB rebases clean.
4. **USB Composite Interface Isolation:** TONEX ONE enumerates as a USB Composite Device (UAC Audio + CDC-ACM Serial). `usb-serial-for-android` MUST claim ONLY CDC control/data interfaces. Never issue a USB device reset or claim USB Audio Class (`0x01`) interfaces while audio is active, or Linux `snd-usb-audio` will drop.
5. **Android 14+ Foreground Service:** Run the Oboe audio engine inside a `ForegroundService` with `foregroundServiceType="microphone|mediaPlayback"` to prevent background throttling/killing during live looping.

## 2. Verified Hardware Profile & Dual-Routing Architecture

### 2.1 Verified Devices
| Device | USB VID:PID | Speed / Class | Audio Format | Key Hardware Invariants |
|---|---|---|---|---|
| **IK Multimedia TONEX ONE** (Stock FW) | `1963:xxxx` (verify PID in Phase 0/1) | USB Composite (UAC + CDC-ACM) | 2-in / 2-out, 24-bit / **44100 Hz** | USB Out 1–2 is **wet processed stereo** by default (dry DI only in Stomp Bypass). USB In 1–2 sums with live guitar at 1/4" TRS Out when Direct Monitoring = ON. |
| **3-in-1 USB-C Hub** | `214b:7250` | `480M` High-Speed, 4-port (**Single-TT**) | N/A (Hub) | Single Transaction Translator shares 12 Mbps across all Full-Speed downstream devices. |
| **3-in-1 Adapter DAC (`JYD USB Audio Device`)** | `2ed6:2019` (Hub Port 4) | `12M` Full-Speed, UAC1, **Playback-only** (`FL FR`) | `S16_LE` (Altset 1) & `S24_3LE` (Altset 2); rates `8000`–`96000` Hz incl. native **44100 Hz**; `ADAPTIVE` sync (`EP 0x01`) | Jack-detect enumeration (only appears when 3.5mm plug is inserted; unplugging disconnects USB immediately). Non-standard descriptor (`invalid interface number: 3`, tolerated by Linux/Android). No capture endpoint (TRS), so Android will not hijack capture from ToneX One. |

### 2.2 Toggleable Audio Routing Modes
The app MUST support runtime toggling between two routing modes:

| Parameter | Mode A: Pedalboard / Direct Return (Default) | Mode B: 3.5mm Adapter Headphone Pass-Through |
|---|---|---|
| **Use Case** | ToneX One 1/4" Out feeds headphones/monitors directly. | ToneX One 1/4" Out feeds downstream analog pedalboard; user monitors on 3.5mm headphones via 3-in-1 USB-C adapter. |
| **Oboe Capture Device** | ToneX One (`VID 0x1963`), `44100 Hz`, Exclusive/LowLatency. | ToneX One (`VID 0x1963`), `44100 Hz`, Exclusive/LowLatency. |
| **Oboe Playback Device** | ToneX One (`VID 0x1963`), `44100 Hz`, Exclusive/LowLatency. | `JYD USB Audio Device` (`VID 0x2ed6`), `44100 Hz`, Exclusive/LowLatency (`I16` fallback if single-TT xruns occur). |
| **ToneX One Direct Monitoring** | **ON** (enforced over USB on looper start). | Independent (pedal 1/4" Out goes to analog pedals; unaffected by JYD stream). |
| **Looper Software Input Monitor** | **OFF (Muted)** — Oboe outputs loops + metronome only. Zero-latency live guitar comes from ToneX One hardware mix. | **ON (Software Pass-Through)** — Oboe mixes live ToneX One USB capture + loops + metronome to `JYD` headphones. |
| **Clock Domain Sync** | Single clock domain (same USB device). | **Split clock domain:** `JYD` uses `ADAPTIVE` USB SOF sync vs. ToneX One internal crystal. **Mandatory lock-free SPSC ring buffer + adaptive drift compensation** (fractional delay / dynamic sample drop-dup or lightweight cubic resampler) between capture and playback callbacks. |

### 2.3 Mandatory Mode B Safeguards
- **Explicit Device Binding:** Enumerate `AudioManager.getDevices(GET_DEVICES_INPUTS | GET_DEVICES_OUTPUTS)` and bind Oboe stream `deviceId` explicitly by matching USB product/VID (`0x1963` vs `0x2ed6`). Never rely on Android default routing.
- **Hot-Unplug Recovery (`AAUDIO_ERROR_DISCONNECTED`):** Unplugging 3.5mm headphones immediately disconnects `2ed6:2019`. Implement `oboe::AudioStreamErrorCallback::onErrorAfterClose()` to tear down the output stream cleanly, preserve recorded loop buffers in RAM, pause pass-through, and notify UI (or auto-fallback to Mode A) without crashing.
- **Single-TT Bandwidth Fallback:** If Phase 1 exhibits audio xruns when `214b:7250` carries ToneX One + `2ed6:2019` simultaneously, downgrade the `JYD` playback stream from `Float`/`I24` (`Altset 2`) to `AudioFormat::I16` (`Altset 1`) to halve playback isochronous bandwidth.

## 3. Remaining Unknowns (Gate-Bound)
- **U1 (Phase 1):** Android kernel coexistence of `snd-usb-audio` + `usb-serial-for-android` CDC claim on target Android phone without audio dropouts.
- **U2 (Phase 0):** Exact byte offset / packet structure of the **Direct Monitoring** global parameter in TUSB (`docs/protocol-notes.md`; cross-reference `Builty/TonexOneController` if absent).
- **U3 (Phase 1):** Measured round-trip latency in samples for Mode A and Mode B (used for overdub alignment compensation).
- **U4 (Phase 1):** Isochronous stability on the `214b:7250` single-TT hub with ToneX One + `2ed6:2019` active concurrently (verify 24-bit vs 16-bit `Altset 1` xrun count).

## 4. Development Wiring & Debug Workflow
- **Phone ↔ Hardware:** ToneX One powered via 9V DC (≥120 mA) → USB-C into 3-in-1 adapter (`214b:7250`) → Android Phone USB-C. Headphones plugged into 3-in-1 adapter 3.5mm jack for Mode B tests.
- **Linux PC ↔ Phone:** Wireless ADB (`adb pair` / `adb connect`) over Wi-Fi since Phone USB-C is occupied in USB Host mode. Verify active USB enumeration via `adb shell dumpsys usb` and `adb shell dumpsys media.audio_flinger`.

## 5. Phased Execution Plan

### Phase 0 — Read-Only Audit (No Source Edits)
- Inspect `orbit-looper/`: catalog all C++ DSP files, list every JUCE dependency, classify trivial vs. entangled.
- Inspect `tusb/`: map `UsbManager` / `usb-serial-for-android` interface claim path, BLE/USB MIDI router, global BPM state/USB write, Compose navigation, and check `U2` (Direct Monitoring global param).
- **Deliverable:** `AUDIT.md`. Do not modify any source file.

### Phase 1 — Hardware Coexistence & Dual-Mode Spike (Fail-Fast Gate)
- On a scratch branch of `tusb/`, add Google Oboe (Prefab/CMake) in `:looper`.
- Test **Mode A**: full-duplex `44100 Hz` Oboe on ToneX One while hammering TUSB preset switches + `0x0309` knob writes. Measure `U1` and `U3`.
- Test **Mode B**: ToneX One capture (`44100 Hz`) → SPSC ring buffer → `JYD` (`2ed6:2019`, `44100 Hz`) playback via `214b:7250` hub while hammering TUSB serial. Test `U4` (24-bit vs `I16` fallback), verify `onErrorAfterClose` hot-unplug survival, and measure `U3`.
- **Exit Gate:** Zero serial disconnects, zero xruns over 5-minute soak, documented latency in `STATE.md`.

### Phase 2 — Pure C++ DSP Extraction (Desktop-First)
- Port Orbit Looper engine (8 non-destructive layers, undo/redo, Classic/Bars/Dynamic modes, sample-accurate metronome, 24-bit stereo WAV export via `dr_wav`) into standalone JUCE-free C++17 library `looper-core` (CMake).
- Add lock-free SPSC command/meter queues and adaptive clock-drift compensator for Mode B.
- Verify all looper modes, overdub alignment, undo/redo, and WAV export with native desktop GoogleTest/CTest unit tests before Android integration.

### Phase 3 — Android Oboe + JNI + Foreground Service
- Wire `looper-core` to Oboe full-duplex / split-device driver and JNI bridge inside `:looper`.
- Implement `ForegroundService` (`microphone|mediaPlayback`), explicit `AudioManager` device binding (`0x1963` / `0x2ed6`), Mode A/B runtime toggle, `U2` Direct Monitoring enforcement, `AAUDIO_ERROR_DISCONNECTED` handler, and sample-accurate overdub latency compensation (`U3`).

### Phase 4 — Compose UI, Unified MIDI Router & Master Clock Sync
- Build Jetpack Compose Looper tab in `:looper` (orbit progress ring, layer list, undo/redo, mode selector, Mode A/B routing switch, WAV export).
- Unify BLE/USB MIDI (including M-Vave Chocolate Plus HID/BLE quirks) in a central Kotlin dispatcher supporting macro actions (e.g., trigger overdub + switch ToneX One preset).
- Bind TUSB global BPM directly to `looper-core` metronome and `Bars` mode.

## 6. Workspace Layout & Session Hygiene
```text
workspace/
├── AGENT_SPEC.md        # This specification (read-only contract)
├── AUDIT.md             # Phase 0 output
├── STATE.md             # Hardware facts verified per phase (VID/PID, burst sizes, latency)
├── tusb/                # Active fork (read/write)
└── orbit-looper/        # Upstream reference clone (read-only)
```

## 7. Curated Reference Links
- TUSB Repository: https://github.com/acf1210/TUSB
- Orbit Looper Repository: https://github.com/dev-dhg/orbit-looper
- ToneX One Protocol Reference (Direct Monitoring global param): https://github.com/Builty/TonexOneController
- Google Oboe (Low-Latency Android Audio & Full-Duplex / Error Handling): https://github.com/google/oboe
- usb-serial-for-android (Composite Interface Claim Reference): https://github.com/mik3y/usb-serial-for-android
- dr_wav (Single-Header Public-Domain WAV I/O): https://github.com/mackron/dr_libs