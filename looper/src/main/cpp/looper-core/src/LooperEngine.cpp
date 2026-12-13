#include "looper_core/LooperEngine.h"

#include "looper_core/WavExporter.h"

#include <algorithm>
#include <chrono>
#include <cmath>

#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
#include <xmmintrin.h>
#endif

namespace looper_core {

namespace {

class ScopedNoDenormals {
public:
    ScopedNoDenormals() noexcept {
#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
        savedMxcsr_ = _mm_getcsr();
        _mm_setcsr(savedMxcsr_ | 0x8040u);
#elif defined(__aarch64__)
        uint64_t fpcr = 0;
        __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
        savedFpcr_ = fpcr;
        fpcr |= (1ULL << 24);
        __asm__ __volatile__("msr fpcr, %0" : : "r"(fpcr));
#endif
    }

    ~ScopedNoDenormals() noexcept {
#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
        _mm_setcsr(savedMxcsr_);
#elif defined(__aarch64__)
        __asm__ __volatile__("msr fpcr, %0" : : "r"(savedFpcr_));
#endif
    }

    ScopedNoDenormals(const ScopedNoDenormals&) = delete;
    ScopedNoDenormals& operator=(const ScopedNoDenormals&) = delete;

private:
#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
    unsigned int savedMxcsr_ = 0;
#elif defined(__aarch64__)
    uint64_t savedFpcr_ = 0;
#endif
};

} // namespace

LooperEngine::LooperEngine() = default;

LooperEngine::~LooperEngine() {
    stopAllocatorThread();
}

void LooperEngine::stopAllocatorThread() {
    if (allocatorThread_.joinable()) {
        {
            std::lock_guard<std::mutex> lock(allocatorMutex_);
            allocatorStop_ = true;
        }
        allocatorCv_.notify_all();
        allocatorThread_.join();
    }
    allocatorStop_ = false;
    allocatorWakeup_.store(false, std::memory_order_release);
}

void LooperEngine::prepare(const EngineConfig& config) {
    stopAllocatorThread();

    config_ = config;
    config_.sampleRate = (config.sampleRate > 0.0) ? config.sampleRate : 44100.0;
    config_.maxLayers = static_cast<uint8_t>(
        std::clamp(static_cast<int>(config.maxLayers), 1, static_cast<int>(kMaxLayers)));
    config_.maxLoopSeconds = (config.maxLoopSeconds > 0.0f) ? config.maxLoopSeconds : 1.0f;

    maxLayers_ = config_.maxLayers;
    preallocateAllLayers_ = config_.preallocateAllLayers;
    maxLoopSamples_ = static_cast<uint32_t>(std::max<long long>(
        1LL, std::llround(config_.sampleRate * static_cast<double>(config_.maxLoopSeconds))));

    commandQueue_.clear();

    metronome_.prepare(config_.sampleRate);

    constexpr float kSmoothMs = 5.0f;
    inputGainSmoothed_.setSampleRate(config_.sampleRate);
    inputGainSmoothed_.setSmoothingTimeMs(kSmoothMs);
    inputGainSmoothed_.reset(1.0f);

    loopGainSmoothed_.setSampleRate(config_.sampleRate);
    loopGainSmoothed_.setSmoothingTimeMs(kSmoothMs);
    loopGainSmoothed_.reset(1.0f);
    loopGainTarget_.store(1.0f, std::memory_order_release);

    metronomeGainSmoothed_.setSampleRate(config_.sampleRate);
    metronomeGainSmoothed_.setSmoothingTimeMs(kSmoothMs);
    metronomeGainSmoothed_.reset(1.0f);

    state_ = LooperState::Empty;
    mode_ = LoopMode::Classic;
    loopLengthSamples_ = 0;
    targetLoopLength_ = 0;
    playheadSample_ = 0;
    writePosition_ = 0;
    activeLayerCount_ = 0;
    recordedLayerCount_ = 0;
    activeLayerIdx_ = -1;
    layersInUseAtomic_.store(0, std::memory_order_release);

    bars_ = 4;
    overdubLatencySamples_ = 0;
    overdubSamplesWritten_ = 0;
    dynamicOverdubPos_ = 0;
    overdubMaxWritePos_ = 0;
    lastOverdubWritePos_ = 0;
    inputMonitorEnabled_ = false;

    const uint8_t initialAllocCount = preallocateAllLayers_
        ? maxLayers_
        : static_cast<uint8_t>(std::min<uint8_t>(2, maxLayers_));

    for (uint8_t i = 0; i < kMaxLayers; ++i) {
        auto& layer = layers_[i];
        layer.length = 0;
        layer.lengthAtomic.store(0, std::memory_order_release);
        layer.needsCleanup.store(false, std::memory_order_release);
        layer.dirtyForAudio = false;
        layer.maxWrittenLength = 0;

        if (i < initialAllocCount) {
            layer.bufferL.assign(maxLoopSamples_, 0.0f);
            layer.bufferR.assign(maxLoopSamples_, 0.0f);
            layer.capacity.store(maxLoopSamples_, std::memory_order_release);
        } else {
            std::vector<float>().swap(layer.bufferL);
            std::vector<float>().swap(layer.bufferR);
            layer.capacity.store(0, std::memory_order_release);
        }
    }

    telemetryMaxLayers_.store(maxLayers_, std::memory_order_release);
    publishTelemetry(0.0f, 0.0f, 0.0f, 0.0f);

    if (!preallocateAllLayers_ && maxLayers_ > 2) {
        allocatorStop_ = false;
        allocatorWakeup_.store(false, std::memory_order_release);
        allocatorThread_ = std::thread(&LooperEngine::allocatorLoop, this);
    }
}

void LooperEngine::reset() {
    commandQueue_.clear();

    state_ = LooperState::Empty;
    loopLengthSamples_ = 0;
    targetLoopLength_ = 0;
    playheadSample_ = 0;
    writePosition_ = 0;
    activeLayerCount_ = 0;
    recordedLayerCount_ = 0;
    activeLayerIdx_ = -1;
    overdubSamplesWritten_ = 0;
    dynamicOverdubPos_ = 0;
    overdubMaxWritePos_ = 0;
    lastOverdubWritePos_ = 0;
    layersInUseAtomic_.store(0, std::memory_order_release);

    for (uint8_t i = 0; i < kMaxLayers; ++i) {
        auto& layer = layers_[i];
        layer.length = 0;
        layer.lengthAtomic.store(0, std::memory_order_release);
        if (layer.dirtyForAudio && !layer.bufferL.empty()) {
            const uint32_t zeroLen = std::min<uint32_t>(
                layer.maxWrittenLength, static_cast<uint32_t>(layer.bufferL.size()));
            std::fill_n(layer.bufferL.data(), zeroLen, 0.0f);
            std::fill_n(layer.bufferR.data(), zeroLen, 0.0f);
        }
        layer.dirtyForAudio = false;
        layer.maxWrittenLength = 0;
        layer.needsCleanup.store(false, std::memory_order_release);
    }

    metronome_.reset();
    inputGainSmoothed_.reset(inputGainSmoothed_.current());
    loopGainSmoothed_.reset(loopGainTarget_.load(std::memory_order_acquire));
    metronomeGainSmoothed_.reset(metronomeGainSmoothed_.current());

    publishTelemetry(0.0f, 0.0f, 0.0f, 0.0f);
}

bool LooperEngine::enqueueCommand(const Command& cmd) {
    const bool pushed = commandQueue_.tryPush(cmd);
    if (!preallocateAllLayers_ && allocatorWakeup_.load(std::memory_order_acquire)) {
        allocatorCv_.notify_one();
    }
    return pushed;
}

void LooperEngine::allocatorLoop() {
    while (true) {
        {
            std::unique_lock<std::mutex> lock(allocatorMutex_);
            allocatorCv_.wait_for(lock, std::chrono::milliseconds(1), [this]() {
                return allocatorStop_ || allocatorWakeup_.load(std::memory_order_acquire);
            });
            if (allocatorStop_) {
                break;
            }
            allocatorWakeup_.store(false, std::memory_order_release);
        }

        const uint8_t inUse = layersInUseAtomic_.load(std::memory_order_acquire);
        const uint8_t targetEnd = static_cast<uint8_t>(
            std::min<uint32_t>(maxLayers_, static_cast<uint32_t>(inUse) + 2u));

        for (uint8_t i = 0; i < targetEnd; ++i) {
            ensureLayerStorage(i, maxLoopSamples_);
        }
    }
}

void LooperEngine::ensureLayerStorage(uint8_t layerIdx, uint32_t targetSamples) {
    if (layerIdx >= maxLayers_) {
        return;
    }

    auto& layer = layers_[layerIdx];
    const uint32_t oldCap = layer.capacity.load(std::memory_order_acquire);
    const bool dirty = layer.needsCleanup.load(std::memory_order_acquire);

    if (oldCap == targetSamples && !dirty) {
        return;
    }

    // Publish capacity = 0 BEFORE checking layersInUseAtomic_ (Dekker handshake)
    layer.capacity.store(0, std::memory_order_seq_cst);

    if (layersInUseAtomic_.load(std::memory_order_seq_cst) > layerIdx) {
        // Audio thread claimed this layer first — yield immediately
        layer.capacity.store(oldCap, std::memory_order_release);
        return;
    }

    if (targetSamples == 0) {
        std::vector<float>().swap(layer.bufferL);
        std::vector<float>().swap(layer.bufferR);
    } else {
        layer.bufferL.assign(targetSamples, 0.0f);
        layer.bufferR.assign(targetSamples, 0.0f);
    }

    layer.length = 0;
    layer.lengthAtomic.store(0, std::memory_order_release);
    layer.dirtyForAudio = false;
    layer.maxWrittenLength = 0;
    layer.needsCleanup.store(false, std::memory_order_release);
    layer.capacity.store(targetSamples, std::memory_order_release);
}

void LooperEngine::zeroLayerPrefixIfDirty(LoopLayer& layer, uint32_t cap) {
    if (layer.dirtyForAudio) {
        const uint32_t zeroLen = std::min(layer.maxWrittenLength, cap);
        if (zeroLen > 0) {
            std::fill_n(layer.bufferL.data(), zeroLen, 0.0f);
            std::fill_n(layer.bufferR.data(), zeroLen, 0.0f);
        }
        layer.dirtyForAudio = false;
        layer.maxWrittenLength = 0;
    }
}

bool LooperEngine::startRecordingBase() {
    auto& base = layers_[0];
    if (base.capacity.load(std::memory_order_acquire) == 0 ||
        base.needsCleanup.load(std::memory_order_acquire)) {
        return false;
    }

    // Publish claim BEFORE re-validating capacity (eliminates Layer 0 TOCTOU race)
    const uint8_t prevInUse = layersInUseAtomic_.load(std::memory_order_relaxed);
    layersInUseAtomic_.store(1, std::memory_order_seq_cst);

    const uint32_t cap0 = base.capacity.load(std::memory_order_seq_cst);
    if (cap0 == 0) {
        layersInUseAtomic_.store(prevInUse, std::memory_order_release);
        return false;
    }

    base.length = 0;
    base.lengthAtomic.store(0, std::memory_order_release);
    base.maxWrittenLength = 0;
    base.dirtyForAudio = false;

    activeLayerIdx_ = 0;
    activeLayerCount_ = 0;
    recordedLayerCount_ = 0;
    writePosition_ = 0;
    playheadSample_ = 0;
    loopLengthSamples_ = 0;

    if (mode_ == LoopMode::Bars) {
        const uint32_t barSamples = metronome_.samplesPerBar();
        const uint32_t barsSamples = std::max<uint32_t>(1u, bars_ * std::max<uint32_t>(1u, barSamples));
        targetLoopLength_ = std::min(barsSamples, cap0);
    } else {
        targetLoopLength_ = cap0;
    }

    metronome_.reset();
    state_ = LooperState::Recording;

    if (!preallocateAllLayers_ && maxLayers_ > 2) {
        allocatorWakeup_.store(true, std::memory_order_release);
    }
    return true;
}

void LooperEngine::finishBaseLayer(uint32_t lengthSamples) {
    auto& base = layers_[0];
    const uint32_t cap0 = base.capacity.load(std::memory_order_relaxed);
    lengthSamples = std::min(lengthSamples, cap0);

    if (lengthSamples == 0) {
        clearAll();
        return;
    }

    if (lengthSamples > kSeamFadeSamples * 2) {
        for (uint32_t i = 0; i < kSeamFadeSamples; ++i) {
            const float fadeGain = static_cast<float>(i) / static_cast<float>(kSeamFadeSamples);
            base.bufferL[i] *= fadeGain;
            base.bufferR[i] *= fadeGain;
            const uint32_t endIdx = lengthSamples - 1u - i;
            base.bufferL[endIdx] *= fadeGain;
            base.bufferR[endIdx] *= fadeGain;
        }
    }

    base.length = lengthSamples;
    base.lengthAtomic.store(lengthSamples, std::memory_order_release);
    activeLayerCount_ = 1;
    recordedLayerCount_ = 1;
    layersInUseAtomic_.store(1, std::memory_order_release);
    loopLengthSamples_ = lengthSamples;
    playheadSample_ = 0;
    writePosition_ = 0;
    activeLayerIdx_ = -1;

    if (!preallocateAllLayers_ && maxLayers_ > 2) {
        allocatorWakeup_.store(true, std::memory_order_release);
    }
}

bool LooperEngine::startOverdub() {
    if (activeLayerCount_ >= maxLayers_ || loopLengthSamples_ == 0) {
        return false;
    }

    const uint8_t targetIdx = activeLayerCount_;
    auto& targetLayer = layers_[targetIdx];
    const uint32_t requiredSamples =
        (mode_ == LoopMode::Dynamic) ? maxLoopSamples_ : loopLengthSamples_;

    if (targetLayer.capacity.load(std::memory_order_acquire) < requiredSamples ||
        targetLayer.needsCleanup.load(std::memory_order_acquire)) {
        if (!preallocateAllLayers_) {
            allocatorWakeup_.store(true, std::memory_order_release);
        }
        return false;
    }

    const uint8_t prevInUse = layersInUseAtomic_.load(std::memory_order_relaxed);
    const uint8_t newInUse = std::max<uint8_t>(prevInUse, static_cast<uint8_t>(targetIdx + 1u));
    layersInUseAtomic_.store(newInUse, std::memory_order_seq_cst);

    const uint32_t cap = targetLayer.capacity.load(std::memory_order_seq_cst);
    if (cap < requiredSamples) {
        layersInUseAtomic_.store(prevInUse, std::memory_order_release);
        return false;
    }

    // Discard stale redo layers if we overdubbed after an undo
    if (activeLayerCount_ < recordedLayerCount_) {
        for (uint8_t k = static_cast<uint8_t>(targetIdx + 1u); k < recordedLayerCount_; ++k) {
            layers_[k].length = 0;
            layers_[k].lengthAtomic.store(0, std::memory_order_release);
            layers_[k].dirtyForAudio = true;
        }
        targetLayer.length = 0;
        targetLayer.lengthAtomic.store(0, std::memory_order_release);
        targetLayer.dirtyForAudio = true;
        recordedLayerCount_ = activeLayerCount_;
        layersInUseAtomic_.store(static_cast<uint8_t>(targetIdx + 1u), std::memory_order_release);
    }

    zeroLayerPrefixIfDirty(targetLayer, cap);
    targetLayer.length = 0;
    targetLayer.lengthAtomic.store(0, std::memory_order_release);

    activeLayerIdx_ = static_cast<int8_t>(targetIdx);
    overdubSamplesWritten_ = 0;
    dynamicOverdubPos_ = playheadSample_;
    overdubMaxWritePos_ = loopLengthSamples_;
    lastOverdubWritePos_ = 0;
    state_ = LooperState::Overdubbing;

    if (!preallocateAllLayers_ && static_cast<uint8_t>(targetIdx + 1u) < maxLayers_) {
        allocatorWakeup_.store(true, std::memory_order_release);
    }
    return true;
}

void LooperEngine::finalizeOverdub() {
    if (activeLayerIdx_ < 0 || activeLayerIdx_ >= static_cast<int8_t>(maxLayers_)) {
        activeLayerIdx_ = -1;
        return;
    }

    auto& layer = layers_[static_cast<size_t>(activeLayerIdx_)];
    const uint32_t cap = layer.capacity.load(std::memory_order_relaxed);
    uint32_t layerLen = (mode_ == LoopMode::Dynamic)
        ? std::max(loopLengthSamples_, overdubMaxWritePos_)
        : loopLengthSamples_;
    layerLen = std::min(layerLen, cap);

    if (layerLen > 0 && overdubSamplesWritten_ >= kOverdubFadeSamples * 2) {
        for (uint32_t k = 0; k < kOverdubFadeSamples; ++k) {
            uint32_t idx = 0;
            if (mode_ == LoopMode::Dynamic) {
                if (lastOverdubWritePos_ <= k) {
                    break;
                }
                idx = lastOverdubWritePos_ - 1u - k;
                if (idx >= layerLen) {
                    continue;
                }
            } else {
                idx = (lastOverdubWritePos_ + layerLen - 1u - k) % layerLen;
            }
            const float fadeGain = static_cast<float>(k) / static_cast<float>(kOverdubFadeSamples);
            layer.bufferL[idx] *= fadeGain;
            layer.bufferR[idx] *= fadeGain;
        }
    }

    layer.length = layerLen;
    layer.lengthAtomic.store(layerLen, std::memory_order_release);
    activeLayerCount_++;
    recordedLayerCount_ = activeLayerCount_;
    layersInUseAtomic_.store(recordedLayerCount_, std::memory_order_release);

    recalculateLoopLength();
    if (loopLengthSamples_ > 0) {
        playheadSample_ = (mode_ == LoopMode::Dynamic)
            ? (dynamicOverdubPos_ % loopLengthSamples_)
            : (playheadSample_ % loopLengthSamples_);
    } else {
        playheadSample_ = 0;
    }

    activeLayerIdx_ = -1;
}

void LooperEngine::recalculateLoopLength() {
    uint32_t maxLen = 0;
    for (uint8_t i = 0; i < activeLayerCount_; ++i) {
        maxLen = std::max(maxLen, layers_[i].length);
    }
    loopLengthSamples_ = maxLen;
}

void LooperEngine::clearAll() {
    for (uint8_t i = 0; i < maxLayers_; ++i) {
        auto& layer = layers_[i];
        if (layer.length > 0 || layer.maxWrittenLength > 0) {
            layer.dirtyForAudio = true;
        }
        layer.length = 0;
        layer.lengthAtomic.store(0, std::memory_order_release);
    }
    activeLayerCount_ = 0;
    recordedLayerCount_ = 0;
    layersInUseAtomic_.store(0, std::memory_order_release);
    loopLengthSamples_ = 0;
    targetLoopLength_ = 0;
    playheadSample_ = 0;
    writePosition_ = 0;
    activeLayerIdx_ = -1;
    overdubSamplesWritten_ = 0;
    dynamicOverdubPos_ = 0;
    overdubMaxWritePos_ = 0;
    lastOverdubWritePos_ = 0;
    state_ = LooperState::Empty;
}

void LooperEngine::handleRecord() {
    switch (state_) {
    case LooperState::Empty:
        startRecordingBase();
        break;
    case LooperState::Recording:
        if (writePosition_ == 0) {
            clearAll();
        } else {
            finishBaseLayer(writePosition_);
            state_ = LooperState::Playing;
        }
        break;
    case LooperState::Playing:
        startOverdub();
        break;
    case LooperState::Overdubbing:
        finalizeOverdub();
        state_ = LooperState::Playing;
        break;
    case LooperState::Stopped:
        playheadSample_ = 0;
        startOverdub();
        break;
    case LooperState::Armed:
        break;
    }
}

void LooperEngine::handlePlay() {
    switch (state_) {
    case LooperState::Recording:
        if (writePosition_ == 0) {
            clearAll();
        } else {
            finishBaseLayer(writePosition_);
            state_ = LooperState::Playing;
        }
        break;
    case LooperState::Overdubbing:
        finalizeOverdub();
        state_ = LooperState::Playing;
        break;
    case LooperState::Stopped:
        if (recordedLayerCount_ > 0) {
            playheadSample_ = 0;
            state_ = LooperState::Playing;
        }
        break;
    case LooperState::Empty:
    case LooperState::Armed:
    case LooperState::Playing:
        break;
    }
}

void LooperEngine::handleStop() {
    switch (state_) {
    case LooperState::Recording:
        if (writePosition_ == 0) {
            clearAll();
        } else {
            finishBaseLayer(writePosition_);
            playheadSample_ = 0;
            state_ = LooperState::Stopped;
        }
        break;
    case LooperState::Overdubbing:
        finalizeOverdub();
        playheadSample_ = 0;
        state_ = LooperState::Stopped;
        break;
    case LooperState::Playing:
        playheadSample_ = 0;
        state_ = LooperState::Stopped;
        break;
    case LooperState::Empty:
    case LooperState::Armed:
    case LooperState::Stopped:
        break;
    }
}

void LooperEngine::handleOverdub() {
    switch (state_) {
    case LooperState::Playing:
        startOverdub();
        break;
    case LooperState::Overdubbing:
        finalizeOverdub();
        state_ = LooperState::Playing;
        break;
    case LooperState::Stopped:
        playheadSample_ = 0;
        startOverdub();
        break;
    case LooperState::Empty:
    case LooperState::Armed:
    case LooperState::Recording:
        break;
    }
}

void LooperEngine::handleFootswitchPress() {
    switch (state_) {
    case LooperState::Empty:
        startRecordingBase();
        break;
    case LooperState::Recording:
        if (writePosition_ == 0) {
            clearAll();
        } else {
            finishBaseLayer(writePosition_);
            state_ = LooperState::Playing;
        }
        break;
    case LooperState::Playing:
        startOverdub();
        break;
    case LooperState::Overdubbing:
        finalizeOverdub();
        state_ = LooperState::Playing;
        break;
    case LooperState::Stopped:
        if (recordedLayerCount_ > 0) {
            playheadSample_ = 0;
            state_ = LooperState::Playing;
        }
        break;
    case LooperState::Armed:
        break;
    }
}

void LooperEngine::handleUndo() {
    if (state_ == LooperState::Overdubbing) {
        if (activeLayerIdx_ >= 0 && activeLayerIdx_ < static_cast<int8_t>(maxLayers_)) {
            auto& layer = layers_[static_cast<size_t>(activeLayerIdx_)];
            layer.length = 0;
            layer.lengthAtomic.store(0, std::memory_order_release);
            layer.dirtyForAudio = true;
        }
        activeLayerIdx_ = -1;
        state_ = LooperState::Playing;
        if (loopLengthSamples_ > 0) {
            playheadSample_ %= loopLengthSamples_;
        } else {
            playheadSample_ = 0;
        }
        return;
    }

    if ((state_ == LooperState::Playing || state_ == LooperState::Stopped) &&
        activeLayerCount_ > 0) {
        --activeLayerCount_;
        recalculateLoopLength();
        if (loopLengthSamples_ > 0) {
            playheadSample_ %= loopLengthSamples_;
        } else {
            playheadSample_ = 0;
        }
    }
}

void LooperEngine::handleRedo() {
    if ((state_ == LooperState::Playing || state_ == LooperState::Stopped) &&
        activeLayerCount_ < recordedLayerCount_) {
        ++activeLayerCount_;
        recalculateLoopLength();
        if (loopLengthSamples_ > 0) {
            playheadSample_ %= loopLengthSamples_;
        }
    }
}

void LooperEngine::handleCommand(const Command& cmd) {
    switch (cmd.type) {
    case CommandType::FootswitchPress:
        handleFootswitchPress();
        break;
    case CommandType::Record:
        handleRecord();
        break;
    case CommandType::Play:
        handlePlay();
        break;
    case CommandType::Stop:
        handleStop();
        break;
    case CommandType::Overdub:
        handleOverdub();
        break;
    case CommandType::Undo:
        handleUndo();
        break;
    case CommandType::Redo:
        handleRedo();
        break;
    case CommandType::Clear:
        clearAll();
        break;
    case CommandType::SetMode: {
        const int32_t m = std::clamp<int32_t>(cmd.intArg, 0, 2);
        mode_ = static_cast<LoopMode>(m);
        break;
    }
    case CommandType::SetBpm:
        metronome_.setBpm(cmd.floatArg);
        break;
    case CommandType::SetBars:
        bars_ = static_cast<uint32_t>(std::clamp<int32_t>(cmd.intArg, 1, 64));
        break;
    case CommandType::SetTimeSigNumerator:
        metronome_.setBeatsPerBar(static_cast<uint8_t>(std::clamp<int32_t>(cmd.intArg, 1, 16)));
        break;
    case CommandType::SetMetronomeEnabled:
        metronome_.setEnabled(cmd.intArg != 0);
        break;
    case CommandType::SetMetronomeGain:
        metronomeGainSmoothed_.setTarget(std::clamp(cmd.floatArg, 0.0f, 2.0f));
        break;
    case CommandType::SetInputMonitorEnabled:
        inputMonitorEnabled_ = (cmd.intArg != 0);
        break;
    case CommandType::SetOverdubLatencySamples:
        overdubLatencySamples_ = static_cast<uint32_t>(std::max<int32_t>(0, cmd.intArg));
        break;
    case CommandType::SetLoopGain: {
        const float g = std::clamp(cmd.floatArg, 0.0f, 2.0f);
        loopGainSmoothed_.setTarget(g);
        loopGainTarget_.store(g, std::memory_order_release);
        break;
    }
    case CommandType::SetInputGain:
        inputGainSmoothed_.setTarget(std::clamp(cmd.floatArg, 0.0f, 4.0f));
        break;
    }
}

void LooperEngine::process(const float* inL, const float* inR,
                           float* outL, float* outR, size_t numSamples) {
    ScopedNoDenormals noDenormals;

    Command cmd{};
    while (commandQueue_.tryPop(cmd)) {
        handleCommand(cmd);
    }

    if (numSamples == 0) {
        publishTelemetry(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    float peakInL = 0.0f;
    float peakInR = 0.0f;
    float peakOutL = 0.0f;
    float peakOutR = 0.0f;

    for (size_t i = 0; i < numSamples; ++i) {
        const float inGain = inputGainSmoothed_.next();
        const float loopGain = loopGainSmoothed_.next();
        const float metroGain = metronomeGainSmoothed_.next();

        const float rawInL = (inL != nullptr) ? inL[i] : 0.0f;
        const float rawInR = (inR != nullptr) ? inR[i] : 0.0f;
        const float dryInL = rawInL * inGain;
        const float dryInR = rawInR * inGain;

        peakInL = std::max(peakInL, std::abs(dryInL));
        peakInR = std::max(peakInR, std::abs(dryInR));

        float loopOutL = 0.0f;
        float loopOutR = 0.0f;

        switch (state_) {
        case LooperState::Empty:
        case LooperState::Armed:
        case LooperState::Stopped:
            break;

        case LooperState::Recording: {
            auto& base = layers_[0];
            const uint32_t cap0 = base.capacity.load(std::memory_order_relaxed);
            if (writePosition_ < cap0 && writePosition_ < targetLoopLength_) {
                base.bufferL[writePosition_] = dryInL;
                base.bufferR[writePosition_] = dryInR;
                base.dirtyForAudio = true;
                ++writePosition_;
                base.maxWrittenLength = std::max(base.maxWrittenLength, writePosition_);
            }
            if (writePosition_ >= targetLoopLength_ || writePosition_ >= cap0) {
                finishBaseLayer(writePosition_);
                state_ = LooperState::Playing;
            }
            break;
        }

        case LooperState::Playing: {
            if (loopLengthSamples_ > 0 && activeLayerCount_ > 0) {
                float sumL = 0.0f;
                float sumR = 0.0f;
                for (uint8_t l = 0; l < activeLayerCount_; ++l) {
                    const auto& layer = layers_[l];
                    if (layer.length > 0) {
                        const uint32_t idx = playheadSample_ % layer.length;
                        sumL += layer.bufferL[idx];
                        sumR += layer.bufferR[idx];
                    }
                }
                loopOutL = sumL * loopGain;
                loopOutR = sumR * loopGain;
                playheadSample_ = (playheadSample_ + 1u) % loopLengthSamples_;
            }
            break;
        }

        case LooperState::Overdubbing: {
            const uint32_t masterLen = loopLengthSamples_;
            if (masterLen > 0 && activeLayerIdx_ >= 0 &&
                activeLayerIdx_ < static_cast<int8_t>(maxLayers_)) {
                float sumL = 0.0f;
                float sumR = 0.0f;
                const uint32_t readBase =
                    (mode_ == LoopMode::Dynamic) ? dynamicOverdubPos_ : playheadSample_;

                for (uint8_t l = 0; l < activeLayerCount_; ++l) {
                    const auto& layer = layers_[l];
                    if (layer.length > 0) {
                        const uint32_t idx = readBase % layer.length;
                        sumL += layer.bufferL[idx];
                        sumR += layer.bufferR[idx];
                    }
                }
                loopOutL = sumL * loopGain;
                loopOutR = sumR * loopGain;

                auto& activeLayer = layers_[static_cast<size_t>(activeLayerIdx_)];
                const uint32_t activeCap = activeLayer.capacity.load(std::memory_order_relaxed);

                uint32_t writePos = 0;
                if (mode_ == LoopMode::Dynamic) {
                    if (dynamicOverdubPos_ >= overdubLatencySamples_) {
                        writePos = dynamicOverdubPos_ - overdubLatencySamples_;
                    } else {
                        const uint32_t effLat = overdubLatencySamples_ % masterLen;
                        writePos = (dynamicOverdubPos_ + masterLen - effLat) % masterLen;
                    }
                } else {
                    const uint32_t effLat = overdubLatencySamples_ % masterLen;
                    writePos = (playheadSample_ + masterLen - effLat) % masterLen;
                }

                float punchGain = 1.0f;
                if (overdubSamplesWritten_ < kOverdubFadeSamples) {
                    punchGain = static_cast<float>(overdubSamplesWritten_) /
                                static_cast<float>(kOverdubFadeSamples);
                }

                if (writePos < activeCap) {
                    activeLayer.bufferL[writePos] += dryInL * punchGain;
                    activeLayer.bufferR[writePos] += dryInR * punchGain;
                    activeLayer.dirtyForAudio = true;
                    activeLayer.maxWrittenLength =
                        std::max(activeLayer.maxWrittenLength, writePos + 1u);
                    lastOverdubWritePos_ = writePos + 1u;
                }

                ++overdubSamplesWritten_;
                playheadSample_ = (playheadSample_ + 1u) % masterLen;

                if (mode_ == LoopMode::Dynamic) {
                    if (dynamicOverdubPos_ >= overdubLatencySamples_) {
                        overdubMaxWritePos_ = std::max(overdubMaxWritePos_, writePos + 1u);
                    }
                    ++dynamicOverdubPos_;
                    const uint32_t effectiveEnd = (dynamicOverdubPos_ >= overdubLatencySamples_)
                        ? (dynamicOverdubPos_ - overdubLatencySamples_)
                        : 0u;
                    if (effectiveEnd >= activeCap) {
                        finalizeOverdub();
                        state_ = LooperState::Playing;
                    }
                }
            }
            break;
        }
        }

        float metroSample = 0.0f;
        bool beatStarted = false;
        bool barStarted = false;
        metronome_.processSample(metroSample, beatStarted, barStarted);
        metroSample *= metroGain;

        const float monitorL = inputMonitorEnabled_ ? dryInL : 0.0f;
        const float monitorR = inputMonitorEnabled_ ? dryInR : 0.0f;
        const float mixL = monitorL + loopOutL + metroSample;
        const float mixR = monitorR + loopOutR + metroSample;

        if (outL != nullptr) {
            outL[i] = mixL;
        }
        if (outR != nullptr) {
            outR[i] = mixR;
        }

        peakOutL = std::max(peakOutL, std::abs(mixL));
        peakOutR = std::max(peakOutR, std::abs(mixR));
    }

    publishTelemetry(peakInL, peakInR, peakOutL, peakOutR);
}

void LooperEngine::publishTelemetry(float peakInL, float peakInR,
                                    float peakOutL, float peakOutR) {
    telemetryState_.store(state_, std::memory_order_release);
    telemetryMode_.store(mode_, std::memory_order_release);
    telemetryLoopLength_.store(loopLengthSamples_, std::memory_order_release);
    const uint32_t pos = (state_ == LooperState::Recording) ? writePosition_ : playheadSample_;
    telemetryPlayhead_.store(pos, std::memory_order_release);
    telemetryActiveLayerCount_.store(activeLayerCount_, std::memory_order_release);
    telemetryRecordedLayerCount_.store(recordedLayerCount_, std::memory_order_release);
    telemetryInputPeakL_.store(peakInL, std::memory_order_relaxed);
    telemetryInputPeakR_.store(peakInR, std::memory_order_relaxed);
    telemetryOutputPeakL_.store(peakOutL, std::memory_order_relaxed);
    telemetryOutputPeakR_.store(peakOutR, std::memory_order_relaxed);
    telemetryBpm_.store(metronome_.bpm(), std::memory_order_relaxed);
    telemetryCurrentBeat_.store(metronome_.currentBeat(), std::memory_order_relaxed);
    telemetryBeatsPerBar_.store(metronome_.beatsPerBar(), std::memory_order_relaxed);
    telemetryMetronomeEnabled_.store(metronome_.isEnabled(), std::memory_order_relaxed);
    telemetryInputMonitorEnabled_.store(inputMonitorEnabled_, std::memory_order_relaxed);
}

TelemetrySnapshot LooperEngine::getTelemetry() const {
    TelemetrySnapshot snap;
    snap.state = telemetryState_.load(std::memory_order_acquire);
    snap.mode = telemetryMode_.load(std::memory_order_acquire);
    snap.loopLengthSamples = telemetryLoopLength_.load(std::memory_order_acquire);
    snap.playheadSample = telemetryPlayhead_.load(std::memory_order_acquire);
    snap.activeLayerCount = telemetryActiveLayerCount_.load(std::memory_order_acquire);
    snap.recordedLayerCount = telemetryRecordedLayerCount_.load(std::memory_order_acquire);
    snap.maxLayers = telemetryMaxLayers_.load(std::memory_order_acquire);
    snap.inputPeakL = telemetryInputPeakL_.load(std::memory_order_relaxed);
    snap.inputPeakR = telemetryInputPeakR_.load(std::memory_order_relaxed);
    snap.outputPeakL = telemetryOutputPeakL_.load(std::memory_order_relaxed);
    snap.outputPeakR = telemetryOutputPeakR_.load(std::memory_order_relaxed);
    snap.bpm = telemetryBpm_.load(std::memory_order_relaxed);
    snap.currentBeat = telemetryCurrentBeat_.load(std::memory_order_relaxed);
    snap.beatsPerBar = telemetryBeatsPerBar_.load(std::memory_order_relaxed);
    snap.metronomeEnabled = telemetryMetronomeEnabled_.load(std::memory_order_relaxed);
    snap.inputMonitorEnabled = telemetryInputMonitorEnabled_.load(std::memory_order_relaxed);
    return snap;
}

bool LooperEngine::exportWav(const std::string& filePath, std::string* errorOut) const {
    const LooperState state = telemetryState_.load(std::memory_order_acquire);
    if (state != LooperState::Playing && state != LooperState::Stopped) {
        if (errorOut != nullptr) {
            *errorOut = "Loop must be Playing or Stopped to export";
        }
        return false;
    }

    const uint8_t activeCount = std::min(
        telemetryActiveLayerCount_.load(std::memory_order_acquire), maxLayers_);
    if (activeCount == 0) {
        if (errorOut != nullptr) {
            *errorOut = "No active layers to export";
        }
        return false;
    }

    uint32_t numSamples = telemetryLoopLength_.load(std::memory_order_acquire);
    const float* layerLPtrs[kMaxLayers] = {};
    const float* layerRPtrs[kMaxLayers] = {};

    for (uint8_t i = 0; i < activeCount; ++i) {
        const auto& layer = layers_[i];
        const uint32_t cap = layer.capacity.load(std::memory_order_acquire);
        if (cap == 0 || layer.bufferL.size() < cap || layer.bufferR.size() < cap) {
            if (errorOut != nullptr) {
                *errorOut = "Layer buffer is not available for export";
            }
            return false;
        }
        numSamples = std::min(numSamples, cap);
        layerLPtrs[i] = layer.bufferL.data();
        layerRPtrs[i] = layer.bufferR.data();
    }

    if (numSamples == 0) {
        if (errorOut != nullptr) {
            *errorOut = "Loop length is zero";
        }
        return false;
    }

    const uint32_t sampleRate = static_cast<uint32_t>(std::llround(config_.sampleRate));
    const float gain = loopGainTarget_.load(std::memory_order_acquire);
    return WavExporter::exportMixdown(
        filePath, layerLPtrs, layerRPtrs, activeCount, numSamples, sampleRate, gain, errorOut);
}

} // namespace looper_core
