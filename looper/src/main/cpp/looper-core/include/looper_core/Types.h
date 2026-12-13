#pragma once

#include <cstdint>

namespace looper_core {

static constexpr uint8_t kMaxLayers = 8;

enum class LooperState : uint8_t {
    Empty = 0,
    Armed,
    Recording,
    Playing,
    Overdubbing,
    Stopped
};

enum class LoopMode : uint8_t {
    Classic = 0,
    Bars,
    Dynamic
};

enum class CommandType : uint8_t {
    FootswitchPress = 0,
    Record,
    Play,
    Stop,
    Overdub,
    Undo,
    Redo,
    Clear,
    SetMode,
    SetBpm,
    SetBars,
    SetTimeSigNumerator,
    SetMetronomeEnabled,
    SetMetronomeGain,
    SetInputMonitorEnabled,
    SetOverdubLatencySamples,
    SetLoopGain,
    SetInputGain
};

struct Command {
    CommandType type = CommandType::FootswitchPress;
    int32_t intArg = 0;
    float floatArg = 0.0f;
};

struct TelemetrySnapshot {
    LooperState state = LooperState::Empty;
    LoopMode mode = LoopMode::Classic;
    uint32_t loopLengthSamples = 0;
    uint32_t playheadSample = 0;
    uint8_t activeLayerCount = 0;
    uint8_t recordedLayerCount = 0;
    uint8_t maxLayers = kMaxLayers;
    float inputPeakL = 0.0f;
    float inputPeakR = 0.0f;
    float outputPeakL = 0.0f;
    float outputPeakR = 0.0f;
    float bpm = 120.0f;
    uint8_t currentBeat = 0;
    uint8_t beatsPerBar = 4;
    bool metronomeEnabled = false;
    bool inputMonitorEnabled = false;
};

struct EngineConfig {
    double sampleRate = 44100.0;
    uint32_t maxBlockSize = 1024;
    uint8_t maxLayers = kMaxLayers;
    float maxLoopSeconds = 120.0f;
    bool preallocateAllLayers = false;
};

} // namespace looper_core
