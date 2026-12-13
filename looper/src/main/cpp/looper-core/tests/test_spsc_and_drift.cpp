#include <gtest/gtest.h>

#include "looper_core/DriftCompensator.h"
#include "looper_core/SmoothedParam.h"
#include "looper_core/SpscQueue.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <thread>
#include <vector>

namespace {

using looper_core::DriftCompensator;
using looper_core::RampType;
using looper_core::SmoothedParam;
using looper_core::SpscQueue;

constexpr double kPi = 3.14159265358979323846;

TEST(SpscQueueTest, EmptyAndFullBehavior) {
    SpscQueue<int, 8> queue;

    EXPECT_TRUE(queue.isEmpty());
    EXPECT_EQ(queue.sizeApprox(), 0u);

    int popped = -1;
    EXPECT_FALSE(queue.tryPop(popped));

    for (int i = 0; i < 8; ++i) {
        EXPECT_TRUE(queue.tryPush(i * 10));
    }
    EXPECT_FALSE(queue.isEmpty());
    EXPECT_EQ(queue.sizeApprox(), 8u);

    // Queue is full; additional push must fail without altering contents.
    EXPECT_FALSE(queue.tryPush(999));
    EXPECT_EQ(queue.sizeApprox(), 8u);

    for (int i = 0; i < 8; ++i) {
        EXPECT_TRUE(queue.tryPop(popped));
        EXPECT_EQ(popped, i * 10);
    }

    EXPECT_TRUE(queue.isEmpty());
    EXPECT_EQ(queue.sizeApprox(), 0u);
    EXPECT_FALSE(queue.tryPop(popped));
}

TEST(SpscQueueTest, WrapAroundAcrossCapacityBoundary) {
    SpscQueue<int, 8> queue;
    int nextPush = 0;
    int nextPop = 0;
    int val = 0;

    // Repeatedly push/pop across the 8-slot boundary to force index wrap-around.
    for (int cycle = 0; cycle < 10; ++cycle) {
        for (int i = 0; i < 5; ++i) {
            EXPECT_TRUE(queue.tryPush(nextPush++));
        }
        for (int i = 0; i < 3; ++i) {
            EXPECT_TRUE(queue.tryPop(val));
            EXPECT_EQ(val, nextPop++);
        }
        for (int i = 0; i < 6; ++i) {
            EXPECT_TRUE(queue.tryPush(nextPush++));
        }
        while (queue.tryPop(val)) {
            EXPECT_EQ(val, nextPop++);
        }
        EXPECT_EQ(nextPop, nextPush);
        EXPECT_TRUE(queue.isEmpty());
    }
}

TEST(SpscQueueTest, MultiThreadedStressZeroLossExactFifo) {
    constexpr uint64_t kItemCount = 100000;
    SpscQueue<uint64_t, 1024> queue;

    std::thread producer([&]() {
        for (uint64_t i = 0; i < kItemCount; ++i) {
            while (!queue.tryPush(i)) {
                std::this_thread::yield();
            }
        }
    });

    uint64_t expected = 0;
    std::thread consumer([&]() {
        uint64_t item = 0;
        while (expected < kItemCount) {
            if (queue.tryPop(item)) {
                EXPECT_EQ(item, expected);
                ++expected;
            } else {
                std::this_thread::yield();
            }
        }
    });

    producer.join();
    consumer.join();

    EXPECT_EQ(expected, kItemCount);
    EXPECT_TRUE(queue.isEmpty());
}

TEST(SmoothedParamTest, LinearRampConvergenceAndReset) {
    SmoothedParam param(RampType::Linear, 44100.0, 10.0f);
    param.reset(0.0f);
    EXPECT_FLOAT_EQ(param.current(), 0.0f);
    EXPECT_FALSE(param.isSmoothing());

    // 10 ms at 44100 Hz = 441 samples.
    param.setTarget(1.0f);
    EXPECT_TRUE(param.isSmoothing());

    float prev = param.current();
    for (int i = 0; i < 440; ++i) {
        const float v = param.next();
        EXPECT_GT(v, prev);
        EXPECT_LT(v, 1.0f);
        prev = v;
    }
    EXPECT_TRUE(param.isSmoothing());

    const float finalVal = param.next();
    EXPECT_FLOAT_EQ(finalVal, 1.0f);
    EXPECT_FALSE(param.isSmoothing());
    EXPECT_FLOAT_EQ(param.next(), 1.0f);

    // Mid-ramp reset snaps immediately.
    param.setTarget(0.25f);
    EXPECT_TRUE(param.isSmoothing());
    (void)param.next();
    param.reset(0.75f);
    EXPECT_FLOAT_EQ(param.current(), 0.75f);
    EXPECT_FALSE(param.isSmoothing());
    EXPECT_FLOAT_EQ(param.next(), 0.75f);
}

TEST(SmoothedParamTest, ExponentialRampConvergenceAndReset) {
    SmoothedParam param(RampType::Exponential, 44100.0, 5.0f);
    param.reset(0.0f);
    param.setTarget(1.0f);
    EXPECT_TRUE(param.isSmoothing());

    float prev = param.current();
    int steps = 0;
    while (param.isSmoothing() && steps < 5000) {
        const float v = param.next();
        EXPECT_GE(v, prev);
        prev = v;
        ++steps;
    }

    EXPECT_FALSE(param.isSmoothing());
    EXPECT_FLOAT_EQ(param.current(), 1.0f);
    EXPECT_GT(steps, 100);
    EXPECT_LT(steps, 5000);

    // Verify ~99.3% convergence within smoothingTimeMs (~221 samples at 5 ms).
    param.reset(0.0f);
    param.setTarget(1.0f);
    float valAtTimeMs = 0.0f;
    for (int i = 0; i < 221; ++i) {
        valAtTimeMs = param.next();
    }
    EXPECT_GT(valAtTimeMs, 0.99f);

    param.reset(-0.5f);
    EXPECT_FLOAT_EQ(param.current(), -0.5f);
    EXPECT_FALSE(param.isSmoothing());
    EXPECT_FLOAT_EQ(param.next(), -0.5f);
}

TEST(DriftCompensatorTest, SteadyStatePassthroughFidelity) {
    constexpr size_t kTargetFill = 512;
    constexpr size_t kTestFrames = 4096;
    constexpr double kSampleRate = 44100.0;
    constexpr double kFreqL = 440.0;
    constexpr double kFreqR = 660.0;

    DriftCompensator dc(16384, kTargetFill);

    auto genL = [](size_t idx) -> float {
        return 0.6f * static_cast<float>(std::sin(2.0 * kPi * kFreqL * idx / kSampleRate));
    };
    auto genR = [](size_t idx) -> float {
        return 0.4f * static_cast<float>(std::cos(2.0 * kPi * kFreqR * idx / kSampleRate));
    };

    size_t writeIdx = 0;
    std::vector<float> preL(kTargetFill);
    std::vector<float> preR(kTargetFill);
    for (size_t i = 0; i < kTargetFill; ++i) {
        preL[i] = genL(writeIdx);
        preR[i] = genR(writeIdx);
        ++writeIdx;
    }
    ASSERT_EQ(dc.push(preL.data(), preR.data(), kTargetFill), kTargetFill);

    // Exact 1-frame push/pop cadence keeps fill == targetFillFrames (ratio = 1.0, phase = 0.0),
    // exercising Hermite passthrough at t=0 where output[k] == input[k + 1].
    float inL = 0.0f;
    float inR = 0.0f;
    float outL = 0.0f;
    float outR = 0.0f;
    for (size_t i = 0; i < kTestFrames; ++i) {
        ASSERT_EQ(dc.pop(&outL, &outR, 1), 1u);
        EXPECT_NEAR(outL, genL(i + 1), 1e-6f);
        EXPECT_NEAR(outR, genR(i + 1), 1e-6f);

        inL = genL(writeIdx);
        inR = genR(writeIdx);
        ++writeIdx;
        ASSERT_EQ(dc.push(&inL, &inR, 1), 1u);
    }

    EXPECT_EQ(dc.underrunCount(), 0u);
    EXPECT_EQ(dc.overrunCount(), 0u);
    EXPECT_NEAR(dc.currentRatio(), 1.0, 1e-9);
}

TEST(DriftCompensatorTest, ClockDriftPlusMinus500PpmOver30Seconds) {
    constexpr double kSampleRate = 44100.0;
    constexpr size_t kDurationFrames = 30u * 44100u; // 1,323,000 frames
    constexpr size_t kTargetFill = 512;
    constexpr size_t kCapacity = 16384;
    constexpr size_t kPopBlock = 128;

    for (double ppm : {500.0, -500.0}) {
        DriftCompensator dc(kCapacity, kTargetFill);

        // Prefill targetFillFrames before starting playback.
        std::vector<float> preL(kTargetFill, 0.0f);
        std::vector<float> preR(kTargetFill, 0.0f);
        for (size_t i = 0; i < kTargetFill; ++i) {
            preL[i] = static_cast<float>(std::sin(2.0 * kPi * 220.0 * i / kSampleRate));
            preR[i] = static_cast<float>(std::sin(2.0 * kPi * 330.0 * i / kSampleRate));
        }
        ASSERT_EQ(dc.push(preL.data(), preR.data(), kTargetFill), kTargetFill);

        const double rateRatio = 1.0 + ppm * 1e-6;
        double captureAccum = 0.0;
        size_t captureSampleIdx = kTargetFill;
        size_t totalPopped = 0;
        size_t minFill = kCapacity;
        size_t maxFill = 0;

        std::vector<float> inL(kPopBlock + 4);
        std::vector<float> inR(kPopBlock + 4);
        std::vector<float> outL(kPopBlock);
        std::vector<float> outR(kPopBlock);

        while (totalPopped < kDurationFrames) {
            captureAccum += static_cast<double>(kPopBlock) * rateRatio;
            const size_t toPush = static_cast<size_t>(captureAccum);
            captureAccum -= static_cast<double>(toPush);

            for (size_t i = 0; i < toPush; ++i) {
                inL[i] = static_cast<float>(
                    std::sin(2.0 * kPi * 220.0 * captureSampleIdx / kSampleRate));
                inR[i] = static_cast<float>(
                    std::sin(2.0 * kPi * 330.0 * captureSampleIdx / kSampleRate));
                ++captureSampleIdx;
            }

            ASSERT_EQ(dc.push(inL.data(), inR.data(), toPush), toPush);
            ASSERT_EQ(dc.pop(outL.data(), outR.data(), kPopBlock), kPopBlock);

            const size_t fill = dc.availableFrames();
            minFill = std::min(minFill, fill);
            maxFill = std::max(maxFill, fill);
            totalPopped += kPopBlock;
        }

        EXPECT_EQ(dc.underrunCount(), 0u) << "ppm=" << ppm;
        EXPECT_EQ(dc.overrunCount(), 0u) << "ppm=" << ppm;
        EXPECT_GT(minFill, 128u) << "ppm=" << ppm;
        EXPECT_LT(maxFill, 1024u) << "ppm=" << ppm;
        EXPECT_NEAR(static_cast<double>(dc.availableFrames()),
                    static_cast<double>(kTargetFill),
                    128.0)
            << "ppm=" << ppm;
        EXPECT_GE(dc.currentRatio(), DriftCompensator::kMinRatio) << "ppm=" << ppm;
        EXPECT_LE(dc.currentRatio(), DriftCompensator::kMaxRatio) << "ppm=" << ppm;
    }
}

} // namespace
