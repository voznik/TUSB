#include "OboeAudioDriver.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace tusb_looper {

namespace {

constexpr float kInt16Scale = 32767.0f;
constexpr float kInt16InvScale = 1.0f / 32768.0f;

inline float clampSample(float v) noexcept {
    if (v > 1.0f) return 1.0f;
    if (v < -1.0f) return -1.0f;
    return v;
}

} // namespace

OboeAudioDriver::OboeAudioDriver()
    : playbackCallback_(std::make_shared<PlaybackCallback>(*this)),
      captureCallback_(std::make_shared<CaptureCallback>(*this)),
      errorCallback_(std::make_shared<ErrorCallback>(*this)) {
    allocateScratchBuffers();
}

OboeAudioDriver::~OboeAudioDriver() {
    stop();
}

void OboeAudioDriver::allocateScratchBuffers() {
    const size_t stereoSize = static_cast<size_t>(kMaxScratchFrames) * 2;
    const size_t monoSize = static_cast<size_t>(kMaxScratchFrames);

    capInterleavedFloat_.assign(stereoSize, 0.0f);
    capInterleavedI16_.assign(stereoSize, 0);
    capL_.assign(monoSize, 0.0f);
    capR_.assign(monoSize, 0.0f);

    playInL_.assign(monoSize, 0.0f);
    playInR_.assign(monoSize, 0.0f);
    playOutL_.assign(monoSize, 0.0f);
    playOutR_.assign(monoSize, 0.0f);
}

void OboeAudioDriver::prepare(double sampleRate,
                              int32_t maxBlockSize,
                              int32_t maxLayers,
                              float maxLoopSeconds) {
    looper_core::EngineConfig config{};
    config.sampleRate = sampleRate > 0.0 ? sampleRate : static_cast<double>(kDefaultSampleRate);
    config.maxBlockSize = maxBlockSize > 0 ? static_cast<uint32_t>(maxBlockSize) : 1024u;
    config.maxLayers = static_cast<uint8_t>(std::clamp(maxLayers, 1, static_cast<int32_t>(looper_core::kMaxLayers)));
    config.maxLoopSeconds = maxLoopSeconds > 0.0f ? maxLoopSeconds : 120.0f;
    config.preallocateAllLayers = false;
    engine_.prepare(config);

    driftCompensator_.configure(looper_core::DriftCompensator::kDefaultCapacityFrames,
                                looper_core::DriftCompensator::kDefaultTargetFillFrames);
}

int32_t OboeAudioDriver::start(RoutingMode mode,
                               int32_t inputDeviceId,
                               int32_t outputDeviceId,
                               bool useI16OutputFallback) {
    stop();

    isDisconnected_.store(false, std::memory_order_release);
    lastErrorCode_.store(0, std::memory_order_release);
    routingMode_.store(mode, std::memory_order_release);

    if (mode == RoutingMode::ModeB) {
        driftCompensator_.reset();
    }

    // Configure input monitor: Mode A monitors via hardware/bypass, Mode B monitors through looper
    looper_core::Command monitorCmd{};
    monitorCmd.type = looper_core::CommandType::SetInputMonitorEnabled;
    monitorCmd.intArg = (mode == RoutingMode::ModeB) ? 1 : 0;
    engine_.enqueueCommand(monitorCmd);

    // 1. Open input stream
    oboe::AudioStreamBuilder inBuilder;
    inBuilder.setDirection(oboe::Direction::Input)
        ->setSampleRate(kDefaultSampleRate)
        ->setChannelCount(oboe::ChannelCount::Stereo)
        ->setFormat(oboe::AudioFormat::Float)
        ->setSharingMode(oboe::SharingMode::Exclusive)
        ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
        ->setErrorCallback(errorCallback_);

    if (inputDeviceId > 0) {
        inBuilder.setDeviceId(inputDeviceId);
    }

    if (mode == RoutingMode::ModeB) {
        inBuilder.setDataCallback(captureCallback_);
    } else {
        inBuilder.setDataCallback(nullptr);
    }

    std::shared_ptr<oboe::AudioStream> inStream;
    oboe::Result result = inBuilder.openStream(inStream);
    if (result != oboe::Result::OK || !inStream) {
        lastErrorCode_.store(static_cast<int32_t>(result), std::memory_order_release);
        return static_cast<int32_t>(result);
    }

    // 2. Open output stream
    oboe::AudioStreamBuilder outBuilder;
    outBuilder.setDirection(oboe::Direction::Output)
        ->setSampleRate(kDefaultSampleRate)
        ->setChannelCount(oboe::ChannelCount::Stereo)
        ->setFormat(useI16OutputFallback ? oboe::AudioFormat::I16 : oboe::AudioFormat::Float)
        ->setSharingMode(oboe::SharingMode::Exclusive)
        ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
        ->setDataCallback(playbackCallback_)
        ->setErrorCallback(errorCallback_);

    if (outputDeviceId > 0) {
        outBuilder.setDeviceId(outputDeviceId);
    }

    std::shared_ptr<oboe::AudioStream> outStream;
    result = outBuilder.openStream(outStream);
    if (result != oboe::Result::OK || !outStream) {
        inStream->close();
        lastErrorCode_.store(static_cast<int32_t>(result), std::memory_order_release);
        return static_cast<int32_t>(result);
    }

    inputFormat_.store(inStream->getFormat(), std::memory_order_release);
    outputFormat_.store(outStream->getFormat(), std::memory_order_release);
    cachedFramesPerBurst_.store(outStream->getFramesPerBurst(), std::memory_order_release);
    cachedSampleRate_.store(outStream->getSampleRate(), std::memory_order_release);
    cachedInputDeviceId_.store(inStream->getDeviceId(), std::memory_order_release);
    cachedOutputDeviceId_.store(outStream->getDeviceId(), std::memory_order_release);

    {
        std::lock_guard<std::mutex> lock(streamMutex_);
        inputStream_ = inStream;
        outputStream_ = outStream;
        rtInputStream_ = (mode == RoutingMode::ModeA) ? inStream.get() : nullptr;
        isRunning_.store(true, std::memory_order_release);
    }

    // 3. Start streams (start input first so data is ready for output)
    result = inStream->requestStart();
    if (result != oboe::Result::OK) {
        stop();
        lastErrorCode_.store(static_cast<int32_t>(result), std::memory_order_release);
        return static_cast<int32_t>(result);
    }

    result = outStream->requestStart();
    if (result != oboe::Result::OK) {
        stop();
        lastErrorCode_.store(static_cast<int32_t>(result), std::memory_order_release);
        return static_cast<int32_t>(result);
    }

    return static_cast<int32_t>(oboe::Result::OK);
}

int32_t OboeAudioDriver::startModeBWithUsbfsCapture(int32_t usbfsFd,
                                                    int32_t endpointAddress,
                                                    int32_t maxPacketSize,
                                                    int32_t subslotSize,
                                                    int32_t bitResolution,
                                                    int32_t channels,
                                                    int32_t outputDeviceId,
                                                    bool useI16OutputFallback) {
    stop();

    isDisconnected_.store(false, std::memory_order_release);
    lastErrorCode_.store(0, std::memory_order_release);
    routingMode_.store(RoutingMode::ModeB, std::memory_order_release);
    driftCompensator_.reset();

    looper_core::Command monitorCmd{};
    monitorCmd.type = looper_core::CommandType::SetInputMonitorEnabled;
    monitorCmd.intArg = 1;
    engine_.enqueueCommand(monitorCmd);

    UsbfsCaptureConfig cfg{};
    cfg.fd = usbfsFd;
    cfg.endpointAddress = endpointAddress;
    cfg.maxPacketSize = maxPacketSize;
    cfg.subslotSize = subslotSize;
    cfg.bitResolution = bitResolution;
    cfg.channels = channels;
    cfg.sampleRate = kDefaultSampleRate;

    if (!usbfsCapture_.start(cfg, &driftCompensator_)) {
        const int32_t errCode = -1000 - std::abs(usbfsCapture_.getStats().lastErrno);
        lastErrorCode_.store(errCode, std::memory_order_release);
        return errCode;
    }

    oboe::AudioStreamBuilder outBuilder;
    outBuilder.setDirection(oboe::Direction::Output)
        ->setSampleRate(kDefaultSampleRate)
        ->setChannelCount(oboe::ChannelCount::Stereo)
        ->setFormat(useI16OutputFallback ? oboe::AudioFormat::I16 : oboe::AudioFormat::Float)
        ->setSharingMode(oboe::SharingMode::Exclusive)
        ->setPerformanceMode(oboe::PerformanceMode::LowLatency)
        ->setDataCallback(playbackCallback_)
        ->setErrorCallback(errorCallback_);

    if (outputDeviceId > 0) {
        outBuilder.setDeviceId(outputDeviceId);
    }

    std::shared_ptr<oboe::AudioStream> outStream;
    oboe::Result result = outBuilder.openStream(outStream);
    if (result != oboe::Result::OK || !outStream) {
        usbfsCapture_.stop();
        lastErrorCode_.store(static_cast<int32_t>(result), std::memory_order_release);
        return static_cast<int32_t>(result);
    }

    inputFormat_.store(oboe::AudioFormat::Float, std::memory_order_release);
    outputFormat_.store(outStream->getFormat(), std::memory_order_release);
    cachedFramesPerBurst_.store(outStream->getFramesPerBurst(), std::memory_order_release);
    cachedSampleRate_.store(outStream->getSampleRate(), std::memory_order_release);
    cachedInputDeviceId_.store(-1963, std::memory_order_release);
    cachedOutputDeviceId_.store(outStream->getDeviceId(), std::memory_order_release);

    {
        std::lock_guard<std::mutex> lock(streamMutex_);
        inputStream_.reset();
        outputStream_ = outStream;
        rtInputStream_ = nullptr;
        isRunning_.store(true, std::memory_order_release);
    }

    result = outStream->requestStart();
    if (result != oboe::Result::OK) {
        stop();
        lastErrorCode_.store(static_cast<int32_t>(result), std::memory_order_release);
        return static_cast<int32_t>(result);
    }

    return static_cast<int32_t>(oboe::Result::OK);
}

int32_t OboeAudioDriver::startModeAWithUsbfsDuplex(int32_t usbfsFd,
                                                   int32_t inEp,
                                                   int32_t inMaxPkt,
                                                   int32_t inSubslot,
                                                   int32_t inBits,
                                                   int32_t inCh,
                                                   int32_t outEp,
                                                   int32_t outMaxPkt,
                                                   int32_t outSubslot,
                                                   int32_t outBits,
                                                   int32_t outCh) {
    stop();

    routingMode_.store(RoutingMode::ModeA, std::memory_order_release);
    isDisconnected_.store(false, std::memory_order_release);
    lastErrorCode_.store(0, std::memory_order_release);

    looper_core::Command monitorCmd{};
    monitorCmd.type = looper_core::CommandType::SetInputMonitorEnabled;
    monitorCmd.intArg = 0;
    engine_.enqueueCommand(monitorCmd);

    UsbfsDuplexConfig cfg{};
    cfg.fd = usbfsFd;
    cfg.inEndpoint = inEp;
    cfg.inMaxPacketSize = inMaxPkt;
    cfg.inSubslotSize = inSubslot;
    cfg.inBitResolution = inBits;
    cfg.inChannels = inCh;
    cfg.outEndpoint = outEp;
    cfg.outMaxPacketSize = outMaxPkt;
    cfg.outSubslotSize = outSubslot;
    cfg.outBitResolution = outBits;
    cfg.outChannels = outCh;
    cfg.sampleRate = kDefaultSampleRate;

    if (!usbfsDuplex_.start(cfg, &engine_)) {
        const int32_t errCode = -1000 - std::abs(usbfsDuplex_.getStats().lastErrno);
        lastErrorCode_.store(errCode, std::memory_order_release);
        return errCode;
    }

    isRunning_.store(true, std::memory_order_release);
    cachedSampleRate_.store(44100, std::memory_order_release);
    cachedFramesPerBurst_.store(176, std::memory_order_release);
    cachedInputDeviceId_.store(-1963, std::memory_order_release);
    cachedOutputDeviceId_.store(-1963, std::memory_order_release);

    return 0;
}

void OboeAudioDriver::stop() {
    std::shared_ptr<oboe::AudioStream> in;
    std::shared_ptr<oboe::AudioStream> out;
    {
        std::lock_guard<std::mutex> lock(streamMutex_);
        isRunning_.store(false, std::memory_order_release);
        rtInputStream_ = nullptr;
        in = std::move(inputStream_);
        out = std::move(outputStream_);
    }

    // Stop output first so Mode A playback callback stops reading from rtInputStream_ before in->close()
    if (out) {
        out->requestStop();
        out->close();
    }
    if (in) {
        in->requestStop();
        in->close();
    }
    usbfsCapture_.stop();
    usbfsDuplex_.stop();
}

bool OboeAudioDriver::sendCommand(looper_core::CommandType type, int32_t intArg, float floatArg) {
    looper_core::Command cmd{};
    cmd.type = type;
    cmd.intArg = intArg;
    cmd.floatArg = floatArg;
    return engine_.enqueueCommand(cmd);
}

looper_core::TelemetrySnapshot OboeAudioDriver::getTelemetry() const {
    return engine_.getTelemetry();
}

AudioDiagnostics OboeAudioDriver::getDiagnostics() const {
    AudioDiagnostics diag{};
    diag.driftUnderruns = static_cast<int64_t>(driftCompensator_.underrunCount());
    diag.driftOverruns = static_cast<int64_t>(driftCompensator_.overrunCount());
    diag.driftRatio = static_cast<float>(driftCompensator_.currentRatio());
    diag.isI16Output = (outputFormat_.load(std::memory_order_acquire) == oboe::AudioFormat::I16);
    diag.isRunning = isRunning_.load(std::memory_order_acquire);
    diag.isDisconnected = isDisconnected_.load(std::memory_order_acquire);
    diag.lastErrorCode = lastErrorCode_.load(std::memory_order_acquire);
    diag.framesPerBurst = cachedFramesPerBurst_.load(std::memory_order_acquire);
    diag.sampleRate = cachedSampleRate_.load(std::memory_order_acquire);
    diag.actualInputDeviceId = cachedInputDeviceId_.load(std::memory_order_acquire);
    diag.actualOutputDeviceId = cachedOutputDeviceId_.load(std::memory_order_acquire);

    const UsbfsDuplexStats duplexStats = usbfsDuplex_.getStats();
    if (duplexStats.running || duplexStats.framesCaptured > 0) {
        diag.usbfsFramesCaptured = static_cast<int64_t>(duplexStats.framesCaptured);
        diag.usbfsFramesPlayed = static_cast<int64_t>(duplexStats.framesPlayed);
        diag.usbfsPacketsError = static_cast<int64_t>(duplexStats.packetsError);
        diag.usbfsLastErrno = duplexStats.lastErrno;
    } else {
        const UsbfsCaptureStats usbfsStats = usbfsCapture_.getStats();
        diag.usbfsFramesCaptured = static_cast<int64_t>(usbfsStats.framesCaptured);
        diag.usbfsPacketsError = static_cast<int64_t>(usbfsStats.packetsError);
        diag.usbfsLastErrno = usbfsStats.lastErrno;
    }

    std::shared_ptr<oboe::AudioStream> in;
    std::shared_ptr<oboe::AudioStream> out;
    {
        std::lock_guard<std::mutex> lock(streamMutex_);
        in = inputStream_;
        out = outputStream_;
    }

    if (out) {
        if (auto xruns = out->getXRunCount()) {
            diag.outputXRuns = xruns.value();
        }
        diag.framesPerBurst = out->getFramesPerBurst();
        diag.sampleRate = out->getSampleRate();
        if (auto latency = out->calculateLatencyMillis()) {
            diag.estimatedLatencyMs = static_cast<float>(latency.value());
        } else if (diag.sampleRate > 0 && diag.framesPerBurst > 0) {
            diag.estimatedLatencyMs =
                static_cast<float>(diag.framesPerBurst) * 2.0f * 1000.0f / static_cast<float>(diag.sampleRate);
        }
    }

    if (in) {
        if (auto xruns = in->getXRunCount()) {
            diag.inputXRuns = xruns.value();
        }
    }

    return diag;
}

bool OboeAudioDriver::exportWav(const std::string& filePath, std::string* errorOut) const {
    return engine_.exportWav(filePath, errorOut);
}

void OboeAudioDriver::setDisconnectListener(std::function<void(int32_t)> listener) {
    std::lock_guard<std::mutex> lock(listenerMutex_);
    disconnectListener_ = std::move(listener);
}

oboe::DataCallbackResult OboeAudioDriver::PlaybackCallback::onAudioReady(
    oboe::AudioStream* audioStream,
    void* audioData,
    int32_t numFrames) {
    return driver_.handlePlayback(audioStream, audioData, numFrames);
}

oboe::DataCallbackResult OboeAudioDriver::CaptureCallback::onAudioReady(
    oboe::AudioStream* audioStream,
    void* audioData,
    int32_t numFrames) {
    return driver_.handleCapture(audioStream, audioData, numFrames);
}

void OboeAudioDriver::ErrorCallback::onErrorAfterClose(oboe::AudioStream* oboeStream,
                                                      oboe::Result error) {
    driver_.handleStreamErrorAfterClose(oboeStream, error);
}

oboe::DataCallbackResult OboeAudioDriver::handleCapture(oboe::AudioStream* /*stream*/,
                                                        const void* audioData,
                                                        int32_t numFrames) {
    if (numFrames <= 0 || audioData == nullptr) {
        return oboe::DataCallbackResult::Continue;
    }

    const oboe::AudioFormat fmt = inputFormat_.load(std::memory_order_relaxed);
    int32_t offset = 0;

    while (offset < numFrames) {
        const int32_t chunk = std::min(numFrames - offset, kMaxScratchFrames);
        if (fmt == oboe::AudioFormat::I16) {
            const auto* src = static_cast<const int16_t*>(audioData) + static_cast<size_t>(offset) * 2;
            deinterleaveI16(src, capL_.data(), capR_.data(), chunk);
        } else {
            const auto* src = static_cast<const float*>(audioData) + static_cast<size_t>(offset) * 2;
            deinterleaveFloat(src, capL_.data(), capR_.data(), chunk);
        }
        driftCompensator_.push(capL_.data(), capR_.data(), static_cast<size_t>(chunk));
        offset += chunk;
    }

    return oboe::DataCallbackResult::Continue;
}

oboe::DataCallbackResult OboeAudioDriver::handlePlayback(oboe::AudioStream* /*stream*/,
                                                         void* audioData,
                                                         int32_t numFrames) {
    if (numFrames <= 0 || audioData == nullptr) {
        return oboe::DataCallbackResult::Continue;
    }

    const RoutingMode mode = routingMode_.load(std::memory_order_relaxed);
    const oboe::AudioFormat inFmt = inputFormat_.load(std::memory_order_relaxed);
    const oboe::AudioFormat outFmt = outputFormat_.load(std::memory_order_relaxed);
    oboe::AudioStream* inStream = rtInputStream_;

    int32_t offset = 0;
    while (offset < numFrames) {
        const int32_t chunk = std::min(numFrames - offset, kMaxScratchFrames);

        if (mode == RoutingMode::ModeA) {
            int32_t framesRead = 0;
            if (inStream != nullptr) {
                if (inFmt == oboe::AudioFormat::I16) {
                    auto res = inStream->read(capInterleavedI16_.data(), chunk, 0);
                    if (res) {
                        framesRead = res.value();
                        if (framesRead > 0) {
                            deinterleaveI16(capInterleavedI16_.data(),
                                            playInL_.data(),
                                            playInR_.data(),
                                            framesRead);
                        }
                    }
                } else {
                    auto res = inStream->read(capInterleavedFloat_.data(), chunk, 0);
                    if (res) {
                        framesRead = res.value();
                        if (framesRead > 0) {
                            deinterleaveFloat(capInterleavedFloat_.data(),
                                              playInL_.data(),
                                              playInR_.data(),
                                              framesRead);
                        }
                    }
                }
            }
            if (framesRead < chunk) {
                const size_t remaining = static_cast<size_t>(chunk - framesRead);
                std::memset(playInL_.data() + framesRead, 0, remaining * sizeof(float));
                std::memset(playInR_.data() + framesRead, 0, remaining * sizeof(float));
            }
        } else {
            driftCompensator_.pop(playInL_.data(), playInR_.data(), static_cast<size_t>(chunk));
        }

        engine_.process(playInL_.data(),
                        playInR_.data(),
                        playOutL_.data(),
                        playOutR_.data(),
                        static_cast<size_t>(chunk));

        if (outFmt == oboe::AudioFormat::I16) {
            auto* dst = static_cast<int16_t*>(audioData) + static_cast<size_t>(offset) * 2;
            interleaveI16(playOutL_.data(), playOutR_.data(), dst, chunk);
        } else {
            auto* dst = static_cast<float*>(audioData) + static_cast<size_t>(offset) * 2;
            interleaveFloat(playOutL_.data(), playOutR_.data(), dst, chunk);
        }

        offset += chunk;
    }

    return oboe::DataCallbackResult::Continue;
}

void OboeAudioDriver::handleStreamErrorAfterClose(oboe::AudioStream* failedStream,
                                                  oboe::Result error) {
    const int32_t errorCode = static_cast<int32_t>(error);
    lastErrorCode_.store(errorCode, std::memory_order_release);
    isRunning_.store(false, std::memory_order_release);

    const bool firstDisconnect = !isDisconnected_.exchange(true, std::memory_order_acq_rel);

    std::shared_ptr<oboe::AudioStream> in;
    std::shared_ptr<oboe::AudioStream> out;
    {
        std::lock_guard<std::mutex> lock(streamMutex_);
        rtInputStream_ = nullptr;
        in = std::move(inputStream_);
        out = std::move(outputStream_);
    }

    // Oboe already closed failedStream before calling onErrorAfterClose; only close the sibling stream.
    if (out && out.get() != failedStream) {
        out->requestStop();
        out->close();
    }
    if (in && in.get() != failedStream) {
        in->requestStop();
        in->close();
    }
    usbfsCapture_.stop();
    usbfsDuplex_.stop();

    if (firstDisconnect) {
        std::function<void(int32_t)> listener;
        {
            std::lock_guard<std::mutex> lock(listenerMutex_);
            listener = disconnectListener_;
        }
        if (listener) {
            listener(errorCode);
        }
    }
}

void OboeAudioDriver::deinterleaveFloat(const float* src,
                                        float* dstL,
                                        float* dstR,
                                        int32_t numFrames) noexcept {
    for (int32_t i = 0; i < numFrames; ++i) {
        dstL[i] = src[i * 2];
        dstR[i] = src[i * 2 + 1];
    }
}

void OboeAudioDriver::deinterleaveI16(const int16_t* src,
                                      float* dstL,
                                      float* dstR,
                                      int32_t numFrames) noexcept {
    for (int32_t i = 0; i < numFrames; ++i) {
        dstL[i] = static_cast<float>(src[i * 2]) * kInt16InvScale;
        dstR[i] = static_cast<float>(src[i * 2 + 1]) * kInt16InvScale;
    }
}

void OboeAudioDriver::interleaveFloat(const float* srcL,
                                      const float* srcR,
                                      float* dst,
                                      int32_t numFrames) noexcept {
    for (int32_t i = 0; i < numFrames; ++i) {
        dst[i * 2] = srcL[i];
        dst[i * 2 + 1] = srcR[i];
    }
}

void OboeAudioDriver::interleaveI16(const float* srcL,
                                    const float* srcR,
                                    int16_t* dst,
                                    int32_t numFrames) noexcept {
    for (int32_t i = 0; i < numFrames; ++i) {
        const float l = clampSample(srcL[i]) * kInt16Scale;
        const float r = clampSample(srcR[i]) * kInt16Scale;
        dst[i * 2] = static_cast<int16_t>(std::lrintf(l));
        dst[i * 2 + 1] = static_cast<int16_t>(std::lrintf(r));
    }
}

} // namespace tusb_looper
