#include <gtest/gtest.h>

#include "dr_wav.h"
#include "looper_core/LooperEngine.h"
#include "looper_core/WavExporter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {

using looper_core::Command;
using looper_core::CommandType;
using looper_core::EngineConfig;
using looper_core::LooperEngine;
using looper_core::LooperState;
namespace WavExporter = looper_core::WavExporter;

constexpr double kPi = 3.14159265358979323846;

struct ScopedFileCleanup {
    std::string path;
    explicit ScopedFileCleanup(std::string p) : path(std::move(p)) {
        std::remove(path.c_str());
    }
    ~ScopedFileCleanup() {
        std::remove(path.c_str());
    }
};

Command makeCmd(CommandType type, int32_t intArg = 0, float floatArg = 0.0f) {
    Command cmd{};
    cmd.type = type;
    cmd.intArg = intArg;
    cmd.floatArg = floatArg;
    return cmd;
}

TEST(WavExporterTest, ExportTwoLayerStereoMixdownAndVerifyWithDrWav) {
    constexpr const char* kOutPath = "/tmp/looper_core_test.wav";
    ScopedFileCleanup cleanup(kOutPath);

    constexpr uint32_t kNumSamples = 8192; // Spans multiple 4096-frame export chunks.
    constexpr uint32_t kSampleRate = 44100;
    constexpr float kGain = 0.75f;

    std::vector<float> layer0L(kNumSamples);
    std::vector<float> layer0R(kNumSamples);
    std::vector<float> layer1L(kNumSamples);
    std::vector<float> layer1R(kNumSamples);

    for (uint32_t i = 0; i < kNumSamples; ++i) {
        layer0L[i] = 0.5f * static_cast<float>(std::sin(2.0 * kPi * 440.0 * i / kSampleRate));
        layer0R[i] = -0.4f * static_cast<float>(std::cos(2.0 * kPi * 550.0 * i / kSampleRate));
        layer1L[i] = 0.3f * static_cast<float>(std::sin(2.0 * kPi * 660.0 * i / kSampleRate));
        layer1R[i] = 0.35f * static_cast<float>(std::sin(2.0 * kPi * 880.0 * i / kSampleRate));
    }

    const float* layerLPtrs[2] = {layer0L.data(), layer1L.data()};
    const float* layerRPtrs[2] = {layer0R.data(), layer1R.data()};

    std::string err;
    ASSERT_TRUE(WavExporter::exportMixdown(
        kOutPath, layerLPtrs, layerRPtrs, 2, kNumSamples, kSampleRate, kGain, &err))
        << err;

    drwav wav{};
    ASSERT_TRUE(drwav_init_file(&wav, kOutPath, nullptr));
    EXPECT_EQ(wav.sampleRate, kSampleRate);
    EXPECT_EQ(wav.channels, 2u);
    EXPECT_EQ(wav.bitsPerSample, 24u);
    EXPECT_EQ(wav.totalPCMFrameCount, static_cast<drwav_uint64>(kNumSamples));

    std::vector<float> decoded(static_cast<size_t>(kNumSamples) * 2u);
    const drwav_uint64 readFrames =
        drwav_read_pcm_frames_f32(&wav, kNumSamples, decoded.data());
    drwav_uninit(&wav);

    ASSERT_EQ(readFrames, static_cast<drwav_uint64>(kNumSamples));
    for (uint32_t i = 0; i < kNumSamples; ++i) {
        const float expectedL = std::clamp((layer0L[i] + layer1L[i]) * kGain, -1.0f, 1.0f);
        const float expectedR = std::clamp((layer0R[i] + layer1R[i]) * kGain, -1.0f, 1.0f);
        EXPECT_NEAR(decoded[static_cast<size_t>(i) * 2u], expectedL, 1e-4f) << "frame=" << i;
        EXPECT_NEAR(decoded[static_cast<size_t>(i) * 2u + 1u], expectedR, 1e-4f) << "frame=" << i;
    }
}

TEST(WavExporterTest, LooperEngineExportWavEndToEnd) {
    constexpr const char* kOutPath = "/tmp/looper_core_engine_test.wav";
    ScopedFileCleanup cleanup(kOutPath);

    constexpr uint32_t kLoopLen = 512;
    constexpr uint32_t kSeamMargin = 64;

    LooperEngine engine;
    EngineConfig cfg{};
    cfg.sampleRate = 44100.0;
    cfg.maxBlockSize = 256;
    cfg.maxLayers = 8;
    cfg.maxLoopSeconds = 5.0f;
    cfg.preallocateAllLayers = true;
    engine.prepare(cfg);

    std::string err;
    // Exporting while Empty must fail cleanly.
    EXPECT_FALSE(engine.exportWav(kOutPath, &err));
    EXPECT_FALSE(err.empty());

    std::vector<float> l0(kLoopLen);
    std::vector<float> r0(kLoopLen);
    std::vector<float> l1(kLoopLen);
    std::vector<float> r1(kLoopLen);
    for (uint32_t i = 0; i < kLoopLen; ++i) {
        l0[i] = 0.35f * static_cast<float>(std::sin(2.0 * kPi * 300.0 * i / 44100.0));
        r0[i] = -0.25f * static_cast<float>(std::cos(2.0 * kPi * 450.0 * i / 44100.0));
        l1[i] = 0.20f * static_cast<float>(std::sin(2.0 * kPi * 600.0 * i / 44100.0));
        r1[i] = 0.30f * static_cast<float>(std::sin(2.0 * kPi * 750.0 * i / 44100.0));
    }

    std::vector<float> outL(256);
    std::vector<float> outR(256);

    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Record)));
    engine.process(l0.data(), r0.data(), outL.data(), outR.data(), 256);
    engine.process(l0.data() + 256, r0.data() + 256, outL.data(), outR.data(), 256);
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    engine.process(nullptr, nullptr, nullptr, nullptr, 0);

    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Stop)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Overdub)));
    engine.process(l1.data(), r1.data(), outL.data(), outR.data(), 256);
    engine.process(l1.data() + 256, r1.data() + 256, outL.data(), outR.data(), 256);
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    engine.process(nullptr, nullptr, nullptr, nullptr, 0);

    ASSERT_EQ(engine.getTelemetry().state, LooperState::Playing);
    ASSERT_EQ(engine.getTelemetry().loopLengthSamples, kLoopLen);
    ASSERT_EQ(engine.getTelemetry().activeLayerCount, 2u);

    err.clear();
    ASSERT_TRUE(engine.exportWav(kOutPath, &err)) << err;

    drwav wav{};
    ASSERT_TRUE(drwav_init_file(&wav, kOutPath, nullptr));
    EXPECT_EQ(wav.sampleRate, 44100u);
    EXPECT_EQ(wav.channels, 2u);
    EXPECT_EQ(wav.bitsPerSample, 24u);
    EXPECT_EQ(wav.totalPCMFrameCount, static_cast<drwav_uint64>(kLoopLen));

    std::vector<float> decoded(static_cast<size_t>(kLoopLen) * 2u);
    const drwav_uint64 readFrames =
        drwav_read_pcm_frames_f32(&wav, kLoopLen, decoded.data());
    drwav_uninit(&wav);
    ASSERT_EQ(readFrames, static_cast<drwav_uint64>(kLoopLen));

    for (uint32_t i = kSeamMargin; i < kLoopLen - kSeamMargin; ++i) {
        EXPECT_NEAR(decoded[static_cast<size_t>(i) * 2u], l0[i] + l1[i], 1e-4f);
        EXPECT_NEAR(decoded[static_cast<size_t>(i) * 2u + 1u], r0[i] + r1[i], 1e-4f);
    }
}

TEST(WavExporterTest, InvalidInputErrorPaths) {
    constexpr const char* kOutPath = "/tmp/looper_core_invalid_test.wav";
    ScopedFileCleanup cleanup(kOutPath);

    std::vector<float> bufL(64, 0.1f);
    std::vector<float> bufR(64, -0.1f);
    const float* layerLPtrs[1] = {bufL.data()};
    const float* layerRPtrs[1] = {bufR.data()};
    std::string err;

    // Empty path.
    EXPECT_FALSE(WavExporter::exportMixdown("", layerLPtrs, layerRPtrs, 1, 64, 44100, 1.0f, &err));
    EXPECT_FALSE(err.empty());

    // Zero layers.
    err.clear();
    EXPECT_FALSE(
        WavExporter::exportMixdown(kOutPath, layerLPtrs, layerRPtrs, 0, 64, 44100, 1.0f, &err));
    EXPECT_FALSE(err.empty());

    // Zero samples.
    err.clear();
    EXPECT_FALSE(
        WavExporter::exportMixdown(kOutPath, layerLPtrs, layerRPtrs, 1, 0, 44100, 1.0f, &err));
    EXPECT_FALSE(err.empty());

    // Zero sampleRate.
    err.clear();
    EXPECT_FALSE(
        WavExporter::exportMixdown(kOutPath, layerLPtrs, layerRPtrs, 1, 64, 0, 1.0f, &err));
    EXPECT_FALSE(err.empty());

    // Null pointer array / channel pointer.
    err.clear();
    EXPECT_FALSE(
        WavExporter::exportMixdown(kOutPath, nullptr, layerRPtrs, 1, 64, 44100, 1.0f, &err));
    EXPECT_FALSE(err.empty());

    const float* nullChPtrs[1] = {nullptr};
    err.clear();
    EXPECT_FALSE(
        WavExporter::exportMixdown(kOutPath, nullChPtrs, layerRPtrs, 1, 64, 44100, 1.0f, &err));
    EXPECT_FALSE(err.empty());

    // Non-finite gain.
    err.clear();
    EXPECT_FALSE(WavExporter::exportMixdown(
        kOutPath, layerLPtrs, layerRPtrs, 1, 64, 44100, std::numeric_limits<float>::quiet_NaN(), &err));
    EXPECT_FALSE(err.empty());
}

} // namespace
