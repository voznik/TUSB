#pragma once

#include "looper_core/Metronome.h"
#include "looper_core/SmoothedParam.h"
#include "looper_core/SpscQueue.h"
#include "looper_core/Types.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace looper_core {

class LooperEngine {
public:
    LooperEngine();
    ~LooperEngine();

    LooperEngine(const LooperEngine&) = delete;
    LooperEngine& operator=(const LooperEngine&) = delete;

    // Lifecycle (non-RT)
    void prepare(const EngineConfig& config);
    void reset();

    // Control (thread-safe from any non-RT single producer thread)
    bool enqueueCommand(const Command& cmd);

    // Audio Thread (strictly RT-safe: zero allocations, zero locks, zero I/O)
    void process(const float* inL, const float* inR,
                 float* outL, float* outR, size_t numSamples);

    // Non-RT Telemetry & Export
    TelemetrySnapshot getTelemetry() const;
    bool exportWav(const std::string& filePath, std::string* errorOut = nullptr) const;

private:
    struct LoopLayer {
        std::vector<float> bufferL;
        std::vector<float> bufferR;
        uint32_t length = 0;
        std::atomic<uint32_t> lengthAtomic{0};
        std::atomic<uint32_t> capacity{0};
        std::atomic<bool> needsCleanup{false};
        bool dirtyForAudio = false;
        uint32_t maxWrittenLength = 0;
    };

    static constexpr size_t kCommandQueueCapacity = 256;
    static constexpr uint32_t kSeamFadeSamples = 64;
    static constexpr uint32_t kOverdubFadeSamples = 64;

    void stopAllocatorThread();
    void allocatorLoop();
    void ensureLayerStorage(uint8_t layerIdx, uint32_t targetSamples);

    // Audio-thread command and state-machine helpers
    void handleCommand(const Command& cmd);
    void handleRecord();
    void handlePlay();
    void handleStop();
    void handleOverdub();
    void handleFootswitchPress();
    void handleUndo();
    void handleRedo();
    void clearAll();

    bool startRecordingBase();
    void finishBaseLayer(uint32_t lengthSamples);
    bool startOverdub();
    void finalizeOverdub();
    void recalculateLoopLength();
    void zeroLayerPrefixIfDirty(LoopLayer& layer, uint32_t cap);
    void publishTelemetry(float peakInL, float peakInR, float peakOutL, float peakOutR);

    EngineConfig config_{};
    uint32_t maxLoopSamples_ = 0;
    uint8_t maxLayers_ = kMaxLayers;
    bool preallocateAllLayers_ = false;

    std::array<LoopLayer, kMaxLayers> layers_{};
    std::atomic<uint8_t> layersInUseAtomic_{0};

    // Background allocator worker (only active when !preallocateAllLayers_)
    std::thread allocatorThread_;
    std::mutex allocatorMutex_;
    std::condition_variable allocatorCv_;
    bool allocatorStop_ = false;
    std::atomic<bool> allocatorWakeup_{false};

    // Lock-free command queue
    SpscQueue<Command, kCommandQueueCapacity> commandQueue_;

    // Audio-thread state machine
    LooperState state_ = LooperState::Empty;
    LoopMode mode_ = LoopMode::Classic;
    uint32_t loopLengthSamples_ = 0;
    uint32_t targetLoopLength_ = 0;
    uint32_t playheadSample_ = 0;
    uint32_t writePosition_ = 0;
    uint8_t activeLayerCount_ = 0;
    uint8_t recordedLayerCount_ = 0;
    int8_t activeLayerIdx_ = -1;

    uint32_t bars_ = 4;
    uint32_t overdubLatencySamples_ = 0;
    uint32_t overdubSamplesWritten_ = 0;
    uint32_t dynamicOverdubPos_ = 0;
    uint32_t overdubMaxWritePos_ = 0;
    uint32_t lastOverdubWritePos_ = 0;
    bool inputMonitorEnabled_ = false;

    Metronome metronome_;
    SmoothedParam inputGainSmoothed_;
    SmoothedParam loopGainSmoothed_;
    SmoothedParam metronomeGainSmoothed_;
    std::atomic<float> loopGainTarget_{1.0f};

    // Lock-free telemetry atomics
    std::atomic<LooperState> telemetryState_{LooperState::Empty};
    std::atomic<LoopMode> telemetryMode_{LoopMode::Classic};
    std::atomic<uint32_t> telemetryLoopLength_{0};
    std::atomic<uint32_t> telemetryPlayhead_{0};
    std::atomic<uint8_t> telemetryActiveLayerCount_{0};
    std::atomic<uint8_t> telemetryRecordedLayerCount_{0};
    std::atomic<uint8_t> telemetryMaxLayers_{kMaxLayers};
    std::atomic<float> telemetryInputPeakL_{0.0f};
    std::atomic<float> telemetryInputPeakR_{0.0f};
    std::atomic<float> telemetryOutputPeakL_{0.0f};
    std::atomic<float> telemetryOutputPeakR_{0.0f};
    std::atomic<float> telemetryBpm_{120.0f};
    std::atomic<uint8_t> telemetryCurrentBeat_{0};
    std::atomic<uint8_t> telemetryBeatsPerBar_{4};
    std::atomic<bool> telemetryMetronomeEnabled_{false};
    std::atomic<bool> telemetryInputMonitorEnabled_{false};
};

} // namespace looper_core
