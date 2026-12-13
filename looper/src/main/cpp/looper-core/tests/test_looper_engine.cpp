#include <gtest/gtest.h>

#include "looper_core/LooperEngine.h"

#include <cmath>
#include <cstdint>
#include <vector>

namespace {

using looper_core::Command;
using looper_core::CommandType;
using looper_core::EngineConfig;
using looper_core::LooperEngine;
using looper_core::LooperState;
using looper_core::LoopMode;
using looper_core::TelemetrySnapshot;

constexpr double kPi = 3.14159265358979323846;

Command makeCmd(CommandType type, int32_t intArg = 0, float floatArg = 0.0f) {
    Command cmd{};
    cmd.type = type;
    cmd.intArg = intArg;
    cmd.floatArg = floatArg;
    return cmd;
}

EngineConfig defaultConfig() {
    EngineConfig cfg{};
    cfg.sampleRate = 44100.0;
    cfg.maxBlockSize = 256;
    cfg.maxLayers = looper_core::kMaxLayers;
    cfg.maxLoopSeconds = 10.0f;
    cfg.preallocateAllLayers = true;
    return cfg;
}

void generateStereoLayer(size_t numSamples,
                         double freqL,
                         double freqR,
                         float ampL,
                         float ampR,
                         std::vector<float>& outL,
                         std::vector<float>& outR) {
    outL.resize(numSamples);
    outR.resize(numSamples);
    for (size_t i = 0; i < numSamples; ++i) {
        outL[i] = ampL * static_cast<float>(std::sin(2.0 * kPi * freqL * i / 44100.0));
        outR[i] = ampR * static_cast<float>(std::cos(2.0 * kPi * freqR * i / 44100.0));
    }
}

void flushCommands(LooperEngine& engine) {
    engine.process(nullptr, nullptr, nullptr, nullptr, 0);
}

void processInBlocks(LooperEngine& engine,
                     const std::vector<float>& inL,
                     const std::vector<float>& inR,
                     std::vector<float>& outL,
                     std::vector<float>& outR,
                     size_t blockSize = 256) {
    const size_t total = inL.size();
    outL.assign(total, 0.0f);
    outR.assign(total, 0.0f);
    size_t offset = 0;
    while (offset < total) {
        const size_t chunk = std::min(blockSize, total - offset);
        engine.process(inL.data() + offset,
                       inR.data() + offset,
                       outL.data() + offset,
                       outR.data() + offset,
                       chunk);
        offset += chunk;
    }
}

TEST(LooperEngineTest, ClassicStereoRecordOverdubUndoRedoAndMaxLayers) {
    constexpr size_t kLoopLen = 1024;
    constexpr size_t kSeamMargin = 64;

    LooperEngine engine;
    engine.prepare(defaultConfig());

    // Prepare 8 distinct stereo signals (different L and R frequencies/amplitudes).
    std::vector<std::vector<float>> layersL(looper_core::kMaxLayers);
    std::vector<std::vector<float>> layersR(looper_core::kMaxLayers);
    for (uint8_t l = 0; l < looper_core::kMaxLayers; ++l) {
        generateStereoLayer(kLoopLen,
                            220.0 + 55.0 * l,
                            330.0 + 70.0 * l,
                            0.10f * (l == 0 ? 3.0f : 1.0f),
                            -0.08f * (l == 0 ? 3.0f : 1.0f),
                            layersL[l],
                            layersR[l]);
    }

    const std::vector<float> zeros(kLoopLen, 0.0f);
    std::vector<float> outL;
    std::vector<float> outR;

    // 1. Record base layer (layer 0).
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Record)));
    processInBlocks(engine, layersL[0], layersR[0], outL, outR);
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    flushCommands(engine);

    TelemetrySnapshot snap = engine.getTelemetry();
    EXPECT_EQ(snap.state, LooperState::Playing);
    EXPECT_EQ(snap.mode, LoopMode::Classic);
    EXPECT_EQ(snap.loopLengthSamples, kLoopLen);
    EXPECT_EQ(snap.activeLayerCount, 1u);
    EXPECT_EQ(snap.recordedLayerCount, 1u);

    // Verify true stereo playback matches layer 0 (outside 64-sample seam fades).
    processInBlocks(engine, zeros, zeros, outL, outR);
    bool stereoDiffObserved = false;
    for (size_t i = kSeamMargin; i < kLoopLen - kSeamMargin; ++i) {
        EXPECT_NEAR(outL[i], layersL[0][i], 1e-5f);
        EXPECT_NEAR(outR[i], layersR[0][i], 1e-5f);
        if (std::abs(outL[i] - outR[i]) > 1e-2f) {
            stereoDiffObserved = true;
        }
    }
    EXPECT_TRUE(stereoDiffObserved);

    // 2. Overdub layer 1.
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Stop)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Overdub)));
    processInBlocks(engine, layersL[1], layersR[1], outL, outR);
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    flushCommands(engine);

    snap = engine.getTelemetry();
    EXPECT_EQ(snap.state, LooperState::Playing);
    EXPECT_EQ(snap.activeLayerCount, 2u);
    EXPECT_EQ(snap.recordedLayerCount, 2u);

    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Stop)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    processInBlocks(engine, zeros, zeros, outL, outR);
    for (size_t i = kSeamMargin; i < kLoopLen - kSeamMargin; ++i) {
        EXPECT_NEAR(outL[i], layersL[0][i] + layersL[1][i], 1e-5f);
        EXPECT_NEAR(outR[i], layersR[0][i] + layersR[1][i], 1e-5f);
    }

    // 3. Undo removes layer 1 from playback while keeping recordedLayerCount == 2.
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Undo)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Stop)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    processInBlocks(engine, zeros, zeros, outL, outR);

    snap = engine.getTelemetry();
    EXPECT_EQ(snap.activeLayerCount, 1u);
    EXPECT_EQ(snap.recordedLayerCount, 2u);
    for (size_t i = kSeamMargin; i < kLoopLen - kSeamMargin; ++i) {
        EXPECT_NEAR(outL[i], layersL[0][i], 1e-5f);
        EXPECT_NEAR(outR[i], layersR[0][i], 1e-5f);
    }

    // 4. Redo restores layer 1.
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Redo)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Stop)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    processInBlocks(engine, zeros, zeros, outL, outR);

    snap = engine.getTelemetry();
    EXPECT_EQ(snap.activeLayerCount, 2u);
    EXPECT_EQ(snap.recordedLayerCount, 2u);
    for (size_t i = kSeamMargin; i < kLoopLen - kSeamMargin; ++i) {
        EXPECT_NEAR(outL[i], layersL[0][i] + layersL[1][i], 1e-5f);
        EXPECT_NEAR(outR[i], layersR[0][i] + layersR[1][i], 1e-5f);
    }

    // 5. Undo then new overdub clears stale redo layers.
    std::vector<float> altL1;
    std::vector<float> altR1;
    generateStereoLayer(kLoopLen, 880.0, 990.0, 0.12f, 0.14f, altL1, altR1);

    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Undo)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Stop)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Overdub)));
    processInBlocks(engine, altL1, altR1, outL, outR);
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    flushCommands(engine);

    snap = engine.getTelemetry();
    EXPECT_EQ(snap.activeLayerCount, 2u);
    EXPECT_EQ(snap.recordedLayerCount, 2u);

    // Redo must have nothing left to restore.
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Redo)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Stop)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    processInBlocks(engine, zeros, zeros, outL, outR);

    snap = engine.getTelemetry();
    EXPECT_EQ(snap.activeLayerCount, 2u);
    EXPECT_EQ(snap.recordedLayerCount, 2u);
    for (size_t i = kSeamMargin; i < kLoopLen - kSeamMargin; ++i) {
        EXPECT_NEAR(outL[i], layersL[0][i] + altL1[i], 1e-5f);
        EXPECT_NEAR(outR[i], layersR[0][i] + altR1[i], 1e-5f);
    }

    // 6. Overdub remaining layers up to all 8 layers.
    for (uint8_t l = 2; l < looper_core::kMaxLayers; ++l) {
        ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Stop)));
        ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Overdub)));
        processInBlocks(engine, layersL[l], layersR[l], outL, outR);
        ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
        flushCommands(engine);
    }

    snap = engine.getTelemetry();
    EXPECT_EQ(snap.state, LooperState::Playing);
    EXPECT_EQ(snap.activeLayerCount, looper_core::kMaxLayers);
    EXPECT_EQ(snap.recordedLayerCount, looper_core::kMaxLayers);

    // Attempting a 9th overdub must stay in Playing with 8 layers.
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Overdub)));
    flushCommands(engine);
    snap = engine.getTelemetry();
    EXPECT_EQ(snap.state, LooperState::Playing);
    EXPECT_EQ(snap.activeLayerCount, looper_core::kMaxLayers);

    // Verify all 8 layers sum accurately.
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Stop)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    processInBlocks(engine, zeros, zeros, outL, outR);
    for (size_t i = kSeamMargin; i < kLoopLen - kSeamMargin; ++i) {
        float expectedL = layersL[0][i] + altL1[i];
        float expectedR = layersR[0][i] + altR1[i];
        for (uint8_t l = 2; l < looper_core::kMaxLayers; ++l) {
            expectedL += layersL[l][i];
            expectedR += layersR[l][i];
        }
        EXPECT_NEAR(outL[i], expectedL, 1e-5f);
        EXPECT_NEAR(outR[i], expectedR, 1e-5f);
    }
}

TEST(LooperEngineTest, BarsModeAutoStopsAtExactNBars) {
    LooperEngine engine;
    EngineConfig cfg = defaultConfig();
    cfg.maxLoopSeconds = 15.0f;
    engine.prepare(cfg);

    constexpr float kBpm = 127.0f;
    constexpr int32_t kBeatsPerBar = 3;
    constexpr int32_t kBars = 2;

    const double exactSpb = (44100.0 * 60.0) / static_cast<double>(kBpm);
    const uint32_t expectedSamplesPerBar = static_cast<uint32_t>(
        std::llround(exactSpb * static_cast<double>(kBeatsPerBar)));
    const uint32_t expectedLoopLen = static_cast<uint32_t>(kBars) * expectedSamplesPerBar;

    ASSERT_TRUE(engine.enqueueCommand(
        makeCmd(CommandType::SetMode, static_cast<int32_t>(LoopMode::Bars))));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::SetBpm, 0, kBpm)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::SetTimeSigNumerator, kBeatsPerBar)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::SetBars, kBars)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Record)));

    constexpr size_t kBlock = 256;
    const std::vector<float> inL(kBlock, 0.25f);
    const std::vector<float> inR(kBlock, -0.25f);
    std::vector<float> outL(kBlock);
    std::vector<float> outR(kBlock);

    bool transitionedToPlaying = false;
    for (int iter = 0; iter < 1000; ++iter) {
        engine.process(inL.data(), inR.data(), outL.data(), outR.data(), kBlock);
        if (engine.getTelemetry().state == LooperState::Playing) {
            transitionedToPlaying = true;
            break;
        }
    }

    ASSERT_TRUE(transitionedToPlaying);
    const TelemetrySnapshot snap = engine.getTelemetry();
    EXPECT_EQ(snap.mode, LoopMode::Bars);
    EXPECT_EQ(snap.loopLengthSamples, expectedLoopLen);
    EXPECT_EQ(snap.activeLayerCount, 1u);
    EXPECT_EQ(snap.recordedLayerCount, 1u);
    EXPECT_EQ(snap.beatsPerBar, static_cast<uint8_t>(kBeatsPerBar));
}

TEST(LooperEngineTest, DynamicModeExpandsLoopLengthWhenOverdubbingPastBase) {
    constexpr size_t kBaseLen = 512;
    constexpr size_t kExpandedLen = 1024;
    constexpr size_t kSeamMargin = 64;

    LooperEngine engine;
    engine.prepare(defaultConfig());

    ASSERT_TRUE(engine.enqueueCommand(
        makeCmd(CommandType::SetMode, static_cast<int32_t>(LoopMode::Dynamic))));
    flushCommands(engine);
    EXPECT_EQ(engine.getTelemetry().mode, LoopMode::Dynamic);

    std::vector<float> baseL;
    std::vector<float> baseR;
    std::vector<float> overL;
    std::vector<float> overR;
    generateStereoLayer(kBaseLen, 300.0, 450.0, 0.3f, -0.2f, baseL, baseR);
    generateStereoLayer(kExpandedLen, 500.0, 700.0, 0.2f, 0.25f, overL, overR);

    std::vector<float> outL;
    std::vector<float> outR;

    // Record base layer of 512 samples.
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Record)));
    processInBlocks(engine, baseL, baseR, outL, outR);
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    flushCommands(engine);

    TelemetrySnapshot snap = engine.getTelemetry();
    EXPECT_EQ(snap.state, LooperState::Playing);
    EXPECT_EQ(snap.loopLengthSamples, kBaseLen);

    // Overdub 1024 samples (past initial 512-sample loop length).
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Stop)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Overdub)));
    flushCommands(engine);
    EXPECT_EQ(engine.getTelemetry().state, LooperState::Overdubbing);

    processInBlocks(engine, overL, overR, outL, outR);
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    flushCommands(engine);

    snap = engine.getTelemetry();
    EXPECT_EQ(snap.state, LooperState::Playing);
    EXPECT_EQ(snap.loopLengthSamples, kExpandedLen);
    EXPECT_EQ(snap.activeLayerCount, 2u);

    // Verify playback across the full expanded 1024-sample loop.
    const std::vector<float> zeros(kExpandedLen, 0.0f);
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Stop)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    processInBlocks(engine, zeros, zeros, outL, outR);

    for (size_t i = kSeamMargin; i < kBaseLen - kSeamMargin; ++i) {
        EXPECT_NEAR(outL[i], baseL[i] + overL[i], 1e-5f);
        EXPECT_NEAR(outR[i], baseR[i] + overR[i], 1e-5f);
    }
    for (size_t i = kBaseLen + kSeamMargin; i < kExpandedLen - kSeamMargin; ++i) {
        EXPECT_NEAR(outL[i], baseL[i % kBaseLen] + overL[i], 1e-5f);
        EXPECT_NEAR(outR[i], baseR[i % kBaseLen] + overR[i], 1e-5f);
    }
}

TEST(LooperEngineTest, OverdubLatencyCompensationShiftsWritePosition) {
    constexpr size_t kLoopLen = 2048;
    constexpr int32_t kLatencySamples = 384;
    constexpr size_t kOverdubSamples = kLoopLen + 256; // 2304 samples (exercises wrap-around too)

    LooperEngine engine;
    engine.prepare(defaultConfig());

    const std::vector<float> baseSilent(kLoopLen, 0.0f);
    std::vector<float> outL;
    std::vector<float> outR;

    // Record a silent 2048-sample base layer so layer 0 contributes 0.
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Record)));
    processInBlocks(engine, baseSilent, baseSilent, outL, outR);
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Stop)));
    flushCommands(engine);

    ASSERT_EQ(engine.getTelemetry().loopLengthSamples, kLoopLen);
    ASSERT_EQ(engine.getTelemetry().state, LooperState::Stopped);

    // Inject two stereo impulses after punch-in settle (>= 64 samples):
    // 1) At sample 512 (playhead=512, written=512 >= 64) -> lands at (512 - 384) = 128.
    // 2) At sample 2176 (playhead=128 < 384, written=2176 >= 64) -> wraps to (128 + 2048 - 384) = 1792.
    // Stop overdub at sample 2304 (lastOverdubWritePos = 1920), so punch-out fade [1856..1919]
    // leaves both 128 and 1792 untouched.
    std::vector<float> overdubInL(kOverdubSamples, 0.0f);
    std::vector<float> overdubInR(kOverdubSamples, 0.0f);
    overdubInL[512] = 0.7f;
    overdubInR[512] = -0.4f;
    overdubInL[2176] = -0.5f;
    overdubInR[2176] = 0.6f;

    ASSERT_TRUE(engine.enqueueCommand(
        makeCmd(CommandType::SetOverdubLatencySamples, kLatencySamples)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Overdub)));
    processInBlocks(engine, overdubInL, overdubInR, outL, outR);
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Stop)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));

    processInBlocks(engine, baseSilent, baseSilent, outL, outR);

    for (size_t i = 0; i < kLoopLen; ++i) {
        if (i == 128) {
            EXPECT_NEAR(outL[i], 0.7f, 1e-6f);
            EXPECT_NEAR(outR[i], -0.4f, 1e-6f);
        } else if (i == 1792) {
            EXPECT_NEAR(outL[i], -0.5f, 1e-6f);
            EXPECT_NEAR(outR[i], 0.6f, 1e-6f);
        } else {
            EXPECT_FLOAT_EQ(outL[i], 0.0f) << "index=" << i;
            EXPECT_FLOAT_EQ(outR[i], 0.0f) << "index=" << i;
        }
    }
}

TEST(LooperEngineTest, InputMonitorModeAVsModeB) {
    constexpr size_t kBlock = 256;
    LooperEngine engine;
    engine.prepare(defaultConfig());

    std::vector<float> inL(kBlock, 0.4f);
    std::vector<float> inR(kBlock, -0.3f);
    std::vector<float> outL(kBlock, 0.0f);
    std::vector<float> outR(kBlock, 0.0f);

    // Mode A (inputMonitorEnabled = false): dry input is muted at output while still recorded.
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::SetInputMonitorEnabled, 0)));
    engine.process(inL.data(), inR.data(), outL.data(), outR.data(), kBlock);
    EXPECT_FALSE(engine.getTelemetry().inputMonitorEnabled);
    for (size_t i = 0; i < kBlock; ++i) {
        EXPECT_FLOAT_EQ(outL[i], 0.0f);
        EXPECT_FLOAT_EQ(outR[i], 0.0f);
    }

    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Record)));
    engine.process(inL.data(), inR.data(), outL.data(), outR.data(), kBlock);
    for (size_t i = 0; i < kBlock; ++i) {
        EXPECT_FLOAT_EQ(outL[i], 0.0f);
        EXPECT_FLOAT_EQ(outR[i], 0.0f);
    }

    // Verify the audio WAS recorded despite monitoring being disabled.
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    const std::vector<float> zeros(kBlock, 0.0f);
    engine.process(zeros.data(), zeros.data(), outL.data(), outR.data(), kBlock);
    for (size_t i = 64; i < kBlock - 64; ++i) {
        EXPECT_NEAR(outL[i], 0.4f, 1e-6f);
        EXPECT_NEAR(outR[i], -0.3f, 1e-6f);
    }

    // Mode B (inputMonitorEnabled = true): dry input passes through to output.
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Clear)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::SetInputMonitorEnabled, 1)));
    engine.process(inL.data(), inR.data(), outL.data(), outR.data(), kBlock);
    EXPECT_TRUE(engine.getTelemetry().inputMonitorEnabled);
    for (size_t i = 0; i < kBlock; ++i) {
        EXPECT_NEAR(outL[i], 0.4f, 1e-6f);
        EXPECT_NEAR(outR[i], -0.3f, 1e-6f);
    }
}

TEST(LooperEngineTest, ClearAndResetReturnToEmptyWithZeroResidualAudio) {
    constexpr size_t kLoopLen = 512;
    LooperEngine engine;
    engine.prepare(defaultConfig());

    const std::vector<float> inL(kLoopLen, 0.5f);
    const std::vector<float> inR(kLoopLen, -0.5f);
    const std::vector<float> zeros(kLoopLen, 0.0f);
    std::vector<float> outL;
    std::vector<float> outR;

    // Record base + overdub.
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Record)));
    processInBlocks(engine, inL, inR, outL, outR);
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Overdub)));
    processInBlocks(engine, inL, inR, outL, outR);
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    flushCommands(engine);
    ASSERT_EQ(engine.getTelemetry().activeLayerCount, 2u);

    // Clear via command queue.
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Clear)));
    processInBlocks(engine, zeros, zeros, outL, outR);

    TelemetrySnapshot snap = engine.getTelemetry();
    EXPECT_EQ(snap.state, LooperState::Empty);
    EXPECT_EQ(snap.loopLengthSamples, 0u);
    EXPECT_EQ(snap.playheadSample, 0u);
    EXPECT_EQ(snap.activeLayerCount, 0u);
    EXPECT_EQ(snap.recordedLayerCount, 0u);
    for (size_t i = 0; i < kLoopLen; ++i) {
        EXPECT_FLOAT_EQ(outL[i], 0.0f);
        EXPECT_FLOAT_EQ(outR[i], 0.0f);
    }

    // Record again and verify reset() also zeroes residual state.
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Record)));
    processInBlocks(engine, inL, inR, outL, outR);
    ASSERT_TRUE(engine.enqueueCommand(makeCmd(CommandType::Play)));
    flushCommands(engine);
    ASSERT_EQ(engine.getTelemetry().state, LooperState::Playing);

    engine.reset();
    snap = engine.getTelemetry();
    EXPECT_EQ(snap.state, LooperState::Empty);
    EXPECT_EQ(snap.loopLengthSamples, 0u);
    EXPECT_EQ(snap.activeLayerCount, 0u);
    EXPECT_EQ(snap.recordedLayerCount, 0u);

    processInBlocks(engine, zeros, zeros, outL, outR);
    for (size_t i = 0; i < kLoopLen; ++i) {
        EXPECT_FLOAT_EQ(outL[i], 0.0f);
        EXPECT_FLOAT_EQ(outR[i], 0.0f);
    }
}

} // namespace
