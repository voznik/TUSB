# TUSB Looper Integration — Technical Reference

**Branch:** `feat/looper-integration` | **License Boundary:** Zero JUCE (`looper-core` is pure C++17 + `dr_wav.h` MIT-0)

---

## 1. Module Isolation (`:looper` vs `:app`)

All DSP, Oboe/JNI, `usbfs` USB audio, ForegroundService, and Compose Looper UI live in `:looper` (`com.opentonex.looper`). `:app` touches only a thin adapter boundary to keep upstream `acf1210/TUSB` rebases clean:

| Hook in `:app` | Purpose |
|---|---|
| `TusbLooperAdapter.kt` | Bridges `PedalViewModel` (`BPM`, `Direct Monitoring`, `Slot`, `Preset`, `Bypass`) to `PedalLooperBridge` |
| `MidiCommandDispatcher.messageInterceptor` / `MidiController` | Pre-dispatch hook for `UnifiedMidiRouter` macros + M-Vave rising-edge debounce (`80 ms`, `>= 64`) |
| `ToneXApp.kt` (`TopLevelDestination.LOOPER`) | Injects `looperContent` composable slot into `ConnectedNavHost` |
| `TonexGlobals.DIRECT_MONITOR` + `TonexMessages` + `PedalState` | Exposes `StateData[len - 7]` (`U2`) without breaking existing state commands |
| `LooperDebugReceiver.kt` | Debug-only (`FLAG_DEBUGGABLE`) ADB broadcast harness (`com.opentonex.looper.DEBUG`, tag `TusbVerify`) |

---

## 2. Verified USB Hardware & Rootless Dual-USB Audio (`usbfs`)

### 2.1 Live USB Topology (Pixel 9 Pro, Android 17, `arm64-v8a`)
- **ToneX One (`0x1963:0x00D1`, FW 1.37, High-Speed):**
  - `intf 0/1`: CDC-ACM Serial (claimed exclusively by `usb-serial-for-android`, no USB reset).
  - `intf 2`: UAC2 AudioControl (`clockSourceId = 7`).
  - `intf 3` `alt 1`: UAC2 Record ISO IN — `ep 0x84`, `attributes = 5` (Async), `maxPacketSize = 56`, `interval = 1`, `subslotSize = 4` (`S32_LE`), `bitResolution = 24`, `channels = 2`, `44100 Hz`.
  - `intf 4` `alt 1`: UAC2 Playback ISO OUT — `ep 0x03` (`maxPacketSize = 56`, `subslotSize = 4`, `24-bit`, `2 ch`) + feedback `ep 0x83` (`attributes = 0x11`, ignored by `Uac2DescriptorParser`).
- **3-in-1 Hub (`0x214b:7250`) + External USB Monitor DAC (`0x2ed6:0x2019` JYD or any USB-C DAC):**
  - `UsbAudioDeviceFinder` selects any non-ToneX USB output automatically (preferring known `UsbAudioQuirkProfiles`, then playback-only USB DACs, then any other USB output). `JYD` requires no custom driver—only a 1-row `UsbAudioQuirkProfile` entry (`hasJackDetectDisconnect = true`).

### 2.2 Android `UsbAlsaManager` Conflict & Solution
Android's `UsbAlsaManager` exposes only **one** USB Audio card to `AudioManager`/Oboe at a time. When JYD (`card=2`) is active, ToneX One (`card=1`) is hidden from `AudioManager`, causing naive Oboe input streams to fall back to the phone microphone (`id = 21`).

**Rootless fix (`Uac2DescriptorParser` + `UsbfsTonexSession` + `UsbfsIsoCapture` / `UsbfsIsoDuplex`):**
1. `UsbDeviceConnection` (`UsbManager.openDevice`) claims **only** ToneX One UAC2 interfaces (`intf 2` AC + `intf 3` Record; plus `intf 4` Playback in Mode A), never touching CDC `intf 0/1`.
2. **Mandatory UAC2 init sequence** (without this order, ToneX One `ep 0x84` returns `actual_length = 0` on all packets):
   1. `setInterface(alt 0)` on streaming interface(s).
   2. `controlTransfer(0x21, 0x01, 0x0100, (clockId << 8) | acIntf, le32(44100), 4)` (`SET_CUR`, verify with `0xA1` `GET_CUR`).
   3. `setInterface(alt 1)` on streaming interface(s).
3. Native `usbfs` (`USBDEVFS_URB_TYPE_ISO` / `USBDEVFS_SUBMITURB` / `USBDEVFS_REAPURBNDELAY` + `poll(POLLOUT)`) runs on a high-priority C++ thread (`PRIO_PROCESS = -19`, zero RT allocations):
   - **Mode B (`UsbfsIsoCapture` → `DriftCompensator` → Oboe JYD OUT):** `8` IN URBs × `32` microframes (`ep 0x84`) → 4-point Catmull-Rom Hermite PI resampler (`[0.995, 1.005]`) → Oboe `Exclusive`/`LowLatency` output on `JYD` (`id = 638`).
   - **Mode A (`UsbfsIsoDuplex`):** `8` IN URBs (`ep 0x84`) + `4` OUT URBs (`ep 0x03`) with Bresenham `44100/8000` framing + `LooperEngine::process()` on ToneX One's own crystal.

---

## 3. `looper-core` C++17 DSP Engine

Location: `looper/src/main/cpp/looper-core/` (standalone CMake target `looper_core`, 20/20 GoogleTest/CTest passing on desktop).
- **RT Audio Thread Rules:** Zero `new`/`malloc`, zero mutexes, zero logging, zero JNI calls inside `LooperEngine::process()`, guarded by RAII `ScopedNoDenormals` (x86 SSE + ARM64 FPCR).
- **Lock-Free Queues:** Cache-line-padded (`alignas(64)`) `SpscQueue<Command, 256>` for Kotlin/UI → audio commands; scalar atomics for `TelemetrySnapshot`.
- **8 Stereo Layers + Undo/Redo:** True stereo `bufferL`/`bufferR` per layer (`activeLayerCount` vs `recordedLayerCount`; new overdub discards redo tail). Background allocator thread + `seq_cst` Dekker publish-then-revalidate eliminates upstream's Layer 0 TOCTOU race.
- **Modes & Alignment:** `Classic`, `Bars` (quantized to `bars * Metronome::samplesPerBar()`), `Dynamic` (length expansion); sample-accurate `overdubLatencySamples` write-index shift with 64-sample punch-in/out de-click fade.
- **24-bit WAV Export:** `WavExporter` uses `dr_wav.h` (`DR_WAVE_FORMAT_PCM`, `channels = 2`, `bitsPerSample = 24`, packed 3-byte LE from `drwav_f32_to_s32` bits `[8..31]`).

---

## 4. Direct Monitoring (`U2`) & `TUSB` Protocol

- **Location:** `StateData[len - 7]` (untagged `u8`: `0x00` = OFF/mute, `0x01` = ON), immediately before `TEMPO_SOURCE` (`len - 6`) and `TEMPO` (`0x88` float LE at `len - 5..len - 1`).
- **Fix Applied:** Upstream `TUSB` hardcoded `body[len - 7] = 1` in `TonexMessages.rebuildStateCommand()` and `PedalState.withPresetInSlot()`. Added `GlobalSetting.DIRECT_MONITOR`, decoded `PedalState.directMonitor`, and added `preserveDirectMonitor = true` in `UsbPedalConnection.writeGlobalState()`.

---

## 5. Toolchain, 16 KB Alignment & Build Commands

- **Host Tools:** Android SDK `android-34`, `build-tools/34.0.0`, NDK `27.3.13750724`, CMake `3.22.1`, `oboe = "1.10.0"`, JDK `17.0.2` (AGP `8.5.2` requires JDK 17/21; fails on JDK 27).
- **16 KB ELF Alignment:** `oboe:1.10.0` + `-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON` + `-Wl,-z,max-page-size=16384` ensures all `arm64-v8a/*.so` (`liboboe.so`, `libtusb_looper_jni.so`, `libc++_shared.so`, `libandroidx.graphics.path.so`) have `0x4000` `LOAD` alignment.
- **Background FGS Safety:** `LooperAudioService.start()` wraps `ContextCompat.startForegroundService()` in `runCatching` to survive Android 14+ `ForegroundServiceStartNotAllowedException` when triggered from background.

```bash
# Desktop C++ DSP tests (20/20)
cmake -S looper/src/main/cpp/looper-core -B /tmp/looper-core-build -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/looper-core-build -j
ctest --test-dir /tmp/looper-core-build --output-on-failure

# Android unit tests & debug APK
JAVA_HOME=~/.local/share/mise/installs/java/17 ANDROID_HOME=/opt/android-sdk bash ./gradlew :looper:testDebugUnitTest :app:testDebugUnitTest :app:assembleDebug
```

---

## 6. Verified Live Results (Pixel 9 Pro, Android 17)

| Gate | Status | Measured Evidence |
|---|---|---|
| **U1** (Serial + Audio Coexistence) | **PASS** | `soak_serial` (10 rapid BPM writes during Mode B record/play): `serialErrors = 0`, `xruns = 0`, `0` disconnects. |
| **U2** (Direct Monitoring `len-7`) | **PASS** | `direct_monitor_off` → `pedalDirectMonitorByte = 0`; `direct_monitor_on` → `1`. |
| **U3** (Mode B Latency) | **MEASURED** | Oboe `framesPerBurst = 96` @ `44100 Hz`, `estimatedLatencyMs = 4.35–7.93 ms` + `512` frames `DriftCompensator` target fill. |
| **U4** (Single-TT Hub `214b:7250`) | **PASS** | Concurrent ToneX One `usbfs` `24-bit` (`subslot = 4`) + JYD `Float` Oboe OUT: `2,569,407` frames (~58s), `0` packet errors, `0` xruns, `0` drift underruns/overruns, `0` phone mic `AudioRecord` streams. |
| **Mode A `usbfs` Duplex** | **Built / Pending Live Test** | Compiled & installed on Pixel 9 Pro; live `start_a` streaming check pending pedal reconnect. |

### Autonomous ADB Verification Commands
```bash
adb shell am broadcast -a com.opentonex.looper.DEBUG -p com.opentonex.controller --es cmd start_b
adb shell am broadcast -a com.opentonex.looper.DEBUG -p com.opentonex.controller --es cmd soak_serial --ei count 10
adb shell am broadcast -a com.opentonex.looper.DEBUG -p com.opentonex.controller --es cmd status
adb logcat -d -s TusbVerify UsbfsTonex UsbfsIso UsbfsDuplex
```
