#include <gtest/gtest.h>

#include "looper_core/Metronome.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {

using looper_core::Metronome;

constexpr double kPi = 3.14159265358979323846;

double dftMagnitude(const std::vector<float>& samples, double freqHz, double sampleRate) {
    double cosSum = 0.0;
    double sinSum = 0.0;
    const double omega = 2.0 * kPi * freqHz / sampleRate;
    for (size_t n = 0; n < samples.size(); ++n) {
        cosSum += static_cast<double>(samples[n]) * std::cos(omega * static_cast<double>(n));
        sinSum += static_cast<double>(samples[n]) * std::sin(omega * static_cast<double>(n));
    }
    return std::hypot(cosSum, sinSum);
}

TEST(MetronomeTest, SampleAccurateBeatsAt120Bpm) {
    constexpr double kSampleRate = 44100.0;
    constexpr uint32_t kExpectedSpb = 22050;
    constexpr int kNumBeats = 16;

    Metronome metro;
    metro.prepare(kSampleRate);
    metro.setBpm(120.0f);
    metro.setBeatsPerBar(4);
    metro.setEnabled(true);

    EXPECT_EQ(metro.samplesPerBeat(), kExpectedSpb);
    EXPECT_DOUBLE_EQ(metro.exactSamplesPerBeat(), 22050.0);

    std::vector<uint64_t> beatPositions;
    std::vector<uint64_t> barPositions;
    const uint64_t totalSamples = static_cast<uint64_t>(kNumBeats) * kExpectedSpb;

    for (uint64_t i = 0; i < totalSamples; ++i) {
        float out = 0.0f;
        bool beatStarted = false;
        bool barStarted = false;
        metro.processSample(out, beatStarted, barStarted);
        if (beatStarted) {
            beatPositions.push_back(i);
        }
        if (barStarted) {
            barPositions.push_back(i);
        }
    }

    ASSERT_EQ(beatPositions.size(), static_cast<size_t>(kNumBeats));
    for (int k = 0; k < kNumBeats; ++k) {
        EXPECT_EQ(beatPositions[static_cast<size_t>(k)],
                  static_cast<uint64_t>(k) * kExpectedSpb);
    }

    ASSERT_EQ(barPositions.size(), static_cast<size_t>(kNumBeats / 4));
    for (size_t b = 0; b < barPositions.size(); ++b) {
        EXPECT_EQ(barPositions[b], static_cast<uint64_t>(b * 4) * kExpectedSpb);
    }
}

TEST(MetronomeTest, NoCumulativeDriftAtNonIntegerBpm) {
    constexpr double kSampleRate = 44100.0;
    constexpr float kBpm = 127.0f;
    constexpr int kMinBeats = 24;

    Metronome metro;
    metro.prepare(kSampleRate);
    metro.setBpm(kBpm);
    metro.setBeatsPerBar(4);
    metro.setEnabled(true);

    const double exactSpb = metro.exactSamplesPerBeat();
    const uint64_t totalSamples =
        static_cast<uint64_t>(std::ceil(exactSpb * static_cast<double>(kMinBeats))) + 100u;

    std::vector<uint64_t> beatPositions;
    for (uint64_t i = 0; i < totalSamples; ++i) {
        float out = 0.0f;
        bool beatStarted = false;
        bool barStarted = false;
        metro.processSample(out, beatStarted, barStarted);
        if (beatStarted) {
            beatPositions.push_back(i);
        }
    }

    ASSERT_GE(beatPositions.size(), static_cast<size_t>(kMinBeats));
    for (size_t k = 0; k < static_cast<size_t>(kMinBeats); ++k) {
        const double idealPos = static_cast<double>(k) * exactSpb;
        const double actualPos = static_cast<double>(beatPositions[k]);
        EXPECT_LE(std::abs(actualPos - idealPos), 1.0) << "beat=" << k;
    }
}

TEST(MetronomeTest, AccentVsRegularAmplitudeAndFrequencyDistinction) {
    constexpr double kSampleRate = 44100.0;
    constexpr size_t kCaptureSamples = 1024;

    Metronome metro;
    metro.prepare(kSampleRate);
    metro.setBpm(120.0f);
    metro.setBeatsPerBar(4);
    metro.setGain(1.0f);
    metro.setEnabled(true);

    std::vector<float> accentClick;
    std::vector<float> regularClick;
    accentClick.reserve(kCaptureSamples);
    regularClick.reserve(kCaptureSamples);

    int beatsSeen = 0;
    size_t samplesSinceBeat = 0;
    bool capturingAccent = false;
    bool capturingRegular = false;

    const uint64_t totalSamples = 2u * 22050u;
    for (uint64_t i = 0; i < totalSamples; ++i) {
        float out = 0.0f;
        bool beatStarted = false;
        bool barStarted = false;
        metro.processSample(out, beatStarted, barStarted);

        if (beatStarted) {
            if (beatsSeen == 0) {
                capturingAccent = true;
                capturingRegular = false;
                samplesSinceBeat = 0;
            } else if (beatsSeen == 1) {
                capturingAccent = false;
                capturingRegular = true;
                samplesSinceBeat = 0;
            }
            ++beatsSeen;
        }

        if (capturingAccent && samplesSinceBeat < kCaptureSamples) {
            accentClick.push_back(out);
            ++samplesSinceBeat;
        } else if (capturingRegular && samplesSinceBeat < kCaptureSamples) {
            regularClick.push_back(out);
            ++samplesSinceBeat;
        }
    }

    ASSERT_EQ(accentClick.size(), kCaptureSamples);
    ASSERT_EQ(regularClick.size(), kCaptureSamples);

    float accentPeak = 0.0f;
    for (float s : accentClick) {
        accentPeak = std::max(accentPeak, std::abs(s));
    }
    float regularPeak = 0.0f;
    for (float s : regularClick) {
        regularPeak = std::max(regularPeak, std::abs(s));
    }

    EXPECT_GT(regularPeak, 0.1f);
    EXPECT_GT(accentPeak, regularPeak * 1.4f);

    const double accentMag1500 = dftMagnitude(accentClick, 1500.0, kSampleRate);
    const double accentMag1000 = dftMagnitude(accentClick, 1000.0, kSampleRate);
    EXPECT_GT(accentMag1500, accentMag1000 * 2.0);

    const double regularMag1000 = dftMagnitude(regularClick, 1000.0, kSampleRate);
    const double regularMag1500 = dftMagnitude(regularClick, 1500.0, kSampleRate);
    EXPECT_GT(regularMag1000, regularMag1500 * 2.0);
}

TEST(MetronomeTest, SamplesPerBarAccuracyAcrossTimeSignatures) {
    struct Case {
        double sampleRate;
        float bpm;
        uint8_t beatsPerBar;
    };

    const std::vector<Case> cases = {
        {44100.0, 120.0f, 1},
        {44100.0, 120.0f, 2},
        {44100.0, 120.0f, 3},
        {44100.0, 120.0f, 4},
        {44100.0, 120.0f, 5},
        {44100.0, 120.0f, 6},
        {44100.0, 120.0f, 7},
        {44100.0, 120.0f, 12},
        {44100.0, 127.0f, 3},
        {44100.0, 127.0f, 4},
        {48000.0, 95.5f, 7},
        {48000.0, 138.25f, 6},
    };

    for (const auto& c : cases) {
        Metronome metro;
        metro.prepare(c.sampleRate);
        metro.setBpm(c.bpm);
        metro.setBeatsPerBar(c.beatsPerBar);

        const double exactSpb = (c.sampleRate * 60.0) / static_cast<double>(c.bpm);
        const uint32_t expectedBarSamples = static_cast<uint32_t>(
            std::llround(exactSpb * static_cast<double>(c.beatsPerBar)));

        EXPECT_EQ(metro.samplesPerBar(), expectedBarSamples)
            << "sr=" << c.sampleRate << " bpm=" << c.bpm
            << " beats=" << static_cast<int>(c.beatsPerBar);
    }
}

} // namespace
