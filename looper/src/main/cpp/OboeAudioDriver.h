#pragma once

#include "UsbfsIsoCapture.h"
#include "UsbfsIsoDuplex.h"
#include "looper_core/DriftCompensator.h"
#include "looper_core/LooperEngine.h"
#include "looper_core/Types.h"

#include <oboe/Oboe.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace tusb_looper {

enum class RoutingMode : int32_t {
    ModeA = 0,
    ModeB = 1
};

struct AudioDiagnostics {
    int64_t outputXRuns = 0;
    int64_t inputXRuns = 0;
    int64_t driftUnderruns = 0;
    int64_t driftOverruns = 0;
    int64_t framesPerBurst = 0;
    int64_t sampleRate = 0;
    bool isI16Output = false;
    bool isRunning = false;
    bool isDisconnected = false;
    int32_t lastErrorCode = 0;
    float estimatedLatencyMs = 0.0f;
    float driftRatio = 1.0f;
    int32_t actualInputDeviceId = 0;
    int32_t actualOutputDeviceId = 0;
    int64_t usbfsFramesCaptured = 0;
    int64_t usbfsFramesPlayed = 0;
    int64_t usbfsPacketsError = 0;
    int32_t usbfsLastErrno = 0;
};

class OboeAudioDriver {
public:
    static constexpr int32_t kMaxScratchFrames = 4096;
    static constexpr int32_t kDefaultSampleRate = 44100;

    OboeAudioDriver();
    ~OboeAudioDriver();

    OboeAudioDriver(const OboeAudioDriver&) = delete;
    OboeAudioDriver& operator=(const OboeAudioDriver&) = delete;

    void prepare(double sampleRate, int32_t maxBlockSize, int32_t maxLayers, float maxLoopSeconds);

    // Returns 0 (oboe::Result::OK) on success, or negative oboe::Result error code on failure.
    int32_t start(RoutingMode mode,
                  int32_t inputDeviceId,
                  int32_t outputDeviceId,
                  bool useI16OutputFallback);
    int32_t startModeBWithUsbfsCapture(int32_t usbfsFd,
                                       int32_t endpointAddress,
                                       int32_t maxPacketSize,
                                       int32_t subslotSize,
                                       int32_t bitResolution,
                                       int32_t channels,
                                       int32_t outputDeviceId,
                                       bool useI16OutputFallback);
    int32_t startModeAWithUsbfsDuplex(int32_t usbfsFd,
                                      int32_t inEp,
                                      int32_t inMaxPkt,
                                      int32_t inSubslot,
                                      int32_t inBits,
                                      int32_t inCh,
                                      int32_t outEp,
                                      int32_t outMaxPkt,
                                      int32_t outSubslot,
                                      int32_t outBits,
                                      int32_t outCh);
    void stop();

    bool sendCommand(looper_core::CommandType type, int32_t intArg, float floatArg);
    looper_core::TelemetrySnapshot getTelemetry() const;
    AudioDiagnostics getDiagnostics() const;
    bool exportWav(const std::string& filePath, std::string* errorOut) const;

    void setDisconnectListener(std::function<void(int32_t)> listener);

private:
    class PlaybackCallback : public oboe::AudioStreamDataCallback {
    public:
        explicit PlaybackCallback(OboeAudioDriver& driver) : driver_(driver) {}
        oboe::DataCallbackResult onAudioReady(oboe::AudioStream* audioStream,
                                              void* audioData,
                                              int32_t numFrames) override;

    private:
        OboeAudioDriver& driver_;
    };

    class CaptureCallback : public oboe::AudioStreamDataCallback {
    public:
        explicit CaptureCallback(OboeAudioDriver& driver) : driver_(driver) {}
        oboe::DataCallbackResult onAudioReady(oboe::AudioStream* audioStream,
                                              void* audioData,
                                              int32_t numFrames) override;

    private:
        OboeAudioDriver& driver_;
    };

    class ErrorCallback : public oboe::AudioStreamErrorCallback {
    public:
        explicit ErrorCallback(OboeAudioDriver& driver) : driver_(driver) {}
        void onErrorAfterClose(oboe::AudioStream* oboeStream, oboe::Result error) override;

    private:
        OboeAudioDriver& driver_;
    };

    oboe::DataCallbackResult handlePlayback(oboe::AudioStream* stream,
                                            void* audioData,
                                            int32_t numFrames);
    oboe::DataCallbackResult handleCapture(oboe::AudioStream* stream,
                                           const void* audioData,
                                           int32_t numFrames);
    void handleStreamErrorAfterClose(oboe::AudioStream* failedStream, oboe::Result error);

    void allocateScratchBuffers();
    static void deinterleaveFloat(const float* src, float* dstL, float* dstR, int32_t numFrames) noexcept;
    static void deinterleaveI16(const int16_t* src, float* dstL, float* dstR, int32_t numFrames) noexcept;
    static void interleaveFloat(const float* srcL, const float* srcR, float* dst, int32_t numFrames) noexcept;
    static void interleaveI16(const float* srcL, const float* srcR, int16_t* dst, int32_t numFrames) noexcept;

    looper_core::LooperEngine engine_;
    looper_core::DriftCompensator driftCompensator_;
    UsbfsIsoCapture usbfsCapture_;
    UsbfsIsoDuplex usbfsDuplex_;

    std::shared_ptr<PlaybackCallback> playbackCallback_;
    std::shared_ptr<CaptureCallback> captureCallback_;
    std::shared_ptr<ErrorCallback> errorCallback_;

    mutable std::mutex streamMutex_;
    std::shared_ptr<oboe::AudioStream> inputStream_;
    std::shared_ptr<oboe::AudioStream> outputStream_;

    // Raw non-owning pointer for RT Mode A inputStream->read() without locking streamMutex_.
    // Valid only while outputStream_ is active; stopped/joined before inputStream_ is closed.
    oboe::AudioStream* rtInputStream_ = nullptr;

    std::atomic<RoutingMode> routingMode_{RoutingMode::ModeA};
    std::atomic<oboe::AudioFormat> inputFormat_{oboe::AudioFormat::Float};
    std::atomic<oboe::AudioFormat> outputFormat_{oboe::AudioFormat::Float};

    std::atomic<bool> isRunning_{false};
    std::atomic<bool> isDisconnected_{false};
    std::atomic<int32_t> lastErrorCode_{0};
    std::atomic<int64_t> cachedFramesPerBurst_{0};
    std::atomic<int64_t> cachedSampleRate_{kDefaultSampleRate};
    std::atomic<int32_t> cachedInputDeviceId_{0};
    std::atomic<int32_t> cachedOutputDeviceId_{0};

    mutable std::mutex listenerMutex_;
    std::function<void(int32_t)> disconnectListener_;

    // Pre-allocated RT scratch buffers for capture / Mode A input read
    std::vector<float> capInterleavedFloat_;
    std::vector<int16_t> capInterleavedI16_;
    std::vector<float> capL_;
    std::vector<float> capR_;

    // Pre-allocated RT scratch buffers for playback callback
    std::vector<float> playInL_;
    std::vector<float> playInR_;
    std::vector<float> playOutL_;
    std::vector<float> playOutR_;
};

} // namespace tusb_looper
