#include "looper_core/Metronome.h"

#include <algorithm>
#include <cmath>

namespace looper_core {

namespace {
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kAccentFreqHz = 1500.0f;
constexpr float kRegularFreqHz = 1000.0f;
constexpr float kAccentAmplitude = 0.85f;
constexpr float kRegularAmplitude = 0.50f;
constexpr double kAccentDurationSec = 0.018;
constexpr double kRegularDurationSec = 0.014;
} // namespace

void Metronome::prepare(double sampleRate) {
    sampleRate_ = (sampleRate > 0.0) ? sampleRate : 44100.0;
    reset();
}

void Metronome::reset() {
    samplesUntilNextBeat_ = 0.0;
    currentBeat_ = 0;
    nextBeatIndex_ = 0;
    clickPhase_ = 0.0f;
    clickFreq_ = kRegularFreqHz;
    clickAmplitude_ = 0.0f;
    clickSamplesRemaining_ = 0;
    clickTotalSamples_ = 0;
}

void Metronome::setBpm(float bpm) {
    bpm_ = std::clamp(bpm, kMinBpm, kMaxBpm);
    const double spb = exactSamplesPerBeat();
    if (samplesUntilNextBeat_ > spb) {
        samplesUntilNextBeat_ = spb;
    }
}

void Metronome::setBeatsPerBar(uint8_t beats) {
    const int clamped = std::clamp(static_cast<int>(beats),
                                   static_cast<int>(kMinBeatsPerBar),
                                   static_cast<int>(kMaxBeatsPerBar));
    beatsPerBar_ = static_cast<uint8_t>(clamped);
    currentBeat_ = static_cast<uint8_t>(currentBeat_ % beatsPerBar_);
    nextBeatIndex_ = static_cast<uint8_t>(nextBeatIndex_ % beatsPerBar_);
}

void Metronome::setBeatMasks(uint16_t accentMask, uint16_t regularMask) {
    accentMask_ = accentMask;
    regularMask_ = regularMask;
}

void Metronome::setEnabled(bool enabled) {
    enabled_ = enabled;
}

void Metronome::setGain(float gain) {
    gain_ = std::clamp(gain, kMinGain, kMaxGain);
}

double Metronome::exactSamplesPerBeat() const {
    return (sampleRate_ * 60.0) / static_cast<double>(bpm_);
}

uint32_t Metronome::samplesPerBeat() const {
    return static_cast<uint32_t>(std::llround(exactSamplesPerBeat()));
}

uint32_t Metronome::samplesPerBar() const {
    return static_cast<uint32_t>(
        std::llround(exactSamplesPerBeat() * static_cast<double>(beatsPerBar_)));
}

void Metronome::triggerClick(bool isAccent) {
    clickFreq_ = isAccent ? kAccentFreqHz : kRegularFreqHz;
    clickAmplitude_ = isAccent ? kAccentAmplitude : kRegularAmplitude;
    const double durSec = isAccent ? kAccentDurationSec : kRegularDurationSec;
    clickTotalSamples_ = std::max<uint32_t>(
        1u, static_cast<uint32_t>(std::llround(sampleRate_ * durSec)));
    clickSamplesRemaining_ = clickTotalSamples_;
    clickPhase_ = 0.0f;
}

void Metronome::processSample(float& outSample, bool& outBeatStarted, bool& outBarStarted) {
    outBeatStarted = false;
    outBarStarted = false;

    if (samplesUntilNextBeat_ <= 0.0) {
        const uint8_t beatIdx = static_cast<uint8_t>(nextBeatIndex_ % beatsPerBar_);
        currentBeat_ = beatIdx;
        outBeatStarted = true;
        outBarStarted = (beatIdx == 0);

        const uint16_t bit = static_cast<uint16_t>(1u << beatIdx);
        if ((accentMask_ & bit) != 0) {
            triggerClick(true);
        } else if ((regularMask_ & bit) != 0) {
            triggerClick(false);
        }

        nextBeatIndex_ = static_cast<uint8_t>((beatIdx + 1u) % beatsPerBar_);
        samplesUntilNextBeat_ += exactSamplesPerBeat();
    }

    float rendered = 0.0f;
    if (clickSamplesRemaining_ > 0) {
        const uint32_t elapsed = clickTotalSamples_ - clickSamplesRemaining_;
        const float t = static_cast<float>(elapsed) / static_cast<float>(clickTotalSamples_);
        const float env = clickAmplitude_ * std::exp(-t * 7.0f) * (1.0f - t);

        rendered = std::sin(clickPhase_ * kTwoPi) * env;

        clickPhase_ += clickFreq_ / static_cast<float>(sampleRate_);
        if (clickPhase_ >= 1.0f) {
            clickPhase_ -= std::floor(clickPhase_);
        }
        --clickSamplesRemaining_;
    }

    outSample = enabled_ ? (rendered * gain_) : 0.0f;
    samplesUntilNextBeat_ -= 1.0;
}

void Metronome::processBlock(float* outL, float* outR, size_t numSamples) {
    for (size_t i = 0; i < numSamples; ++i) {
        float sample = 0.0f;
        bool beatStarted = false;
        bool barStarted = false;
        processSample(sample, beatStarted, barStarted);
        if (outL != nullptr) {
            outL[i] = sample;
        }
        if (outR != nullptr) {
            outR[i] = sample;
        }
    }
}

} // namespace looper_core
