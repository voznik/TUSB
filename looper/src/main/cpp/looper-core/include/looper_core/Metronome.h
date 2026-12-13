#pragma once

#include <cstddef>
#include <cstdint>

namespace looper_core {

class Metronome {
public:
    static constexpr float kMinBpm = 40.0f;
    static constexpr float kMaxBpm = 240.0f;
    static constexpr uint8_t kMinBeatsPerBar = 1;
    static constexpr uint8_t kMaxBeatsPerBar = 16;
    static constexpr float kMinGain = 0.0f;
    static constexpr float kMaxGain = 2.0f;

    Metronome() = default;

    void prepare(double sampleRate);
    void reset();

    void setBpm(float bpm);
    void setBeatsPerBar(uint8_t beats);
    void setBeatMasks(uint16_t accentMask, uint16_t regularMask);
    void setEnabled(bool enabled);
    void setGain(float gain);

    uint32_t samplesPerBeat() const;
    double exactSamplesPerBeat() const;
    uint32_t samplesPerBar() const;

    uint8_t currentBeat() const { return currentBeat_; }
    bool isEnabled() const { return enabled_; }
    float bpm() const { return bpm_; }
    uint8_t beatsPerBar() const { return beatsPerBar_; }
    float gain() const { return gain_; }

    void processSample(float& outSample, bool& outBeatStarted, bool& outBarStarted);
    void processBlock(float* outL, float* outR, size_t numSamples);

private:
    void triggerClick(bool isAccent);

    double sampleRate_ = 44100.0;
    float bpm_ = 120.0f;
    uint8_t beatsPerBar_ = 4;
    uint16_t accentMask_ = 0x0001u;
    uint16_t regularMask_ = 0xFFFFu;
    bool enabled_ = false;
    float gain_ = 1.0f;

    double samplesUntilNextBeat_ = 0.0;
    uint8_t currentBeat_ = 0;
    uint8_t nextBeatIndex_ = 0;

    float clickPhase_ = 0.0f;
    float clickFreq_ = 1000.0f;
    float clickAmplitude_ = 0.0f;
    uint32_t clickSamplesRemaining_ = 0;
    uint32_t clickTotalSamples_ = 0;
};

} // namespace looper_core
