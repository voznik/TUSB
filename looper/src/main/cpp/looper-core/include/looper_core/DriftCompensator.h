#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace looper_core {

// Lock-free SPSC stereo ring buffer with adaptive 4-point Hermite cubic resampling
// for Mode B split-clock-domain USB capture -> speaker playback compensation.
//
// Real-time thread contract:
//   - push() is called exclusively by the capture callback thread.
//   - pop() is called exclusively by the playback callback thread.
//   - Neither push() nor pop() allocates memory or takes locks.
//   - If fewer than 4 frames are available when pop() needs to interpolate
//     (including initial startup before capture pre-fills targetFillFrames),
//     pop() zero-fills remaining output frames and increments underrunCount().
//     Callers/tests should pre-fill ~targetFillFrames before steady-state pop().
class DriftCompensator {
public:
    static constexpr size_t kDefaultCapacityFrames = 16384;
    static constexpr size_t kDefaultTargetFillFrames = 512;
    static constexpr double kMinRatio = 0.995;
    static constexpr double kMaxRatio = 1.005;

    explicit DriftCompensator(size_t capacityFrames = kDefaultCapacityFrames,
                              size_t targetFillFrames = kDefaultTargetFillFrames);

    DriftCompensator(const DriftCompensator&) = delete;
    DriftCompensator& operator=(const DriftCompensator&) = delete;
    DriftCompensator(DriftCompensator&&) = delete;
    DriftCompensator& operator=(DriftCompensator&&) = delete;

    // Non-RT: allocates ring buffers (rounded up to a power of 2, minimum 16 frames)
    // and resets state.
    void configure(size_t capacityFrames = kDefaultCapacityFrames,
                   size_t targetFillFrames = kDefaultTargetFillFrames);

    // Non-RT: clears ring indices, fractional phase, PI integrator, and counters.
    void reset() noexcept;

    // RT capture thread: pushes up to numFrames stereo frames.
    // Drops incoming frames beyond available free space and increments overrunCount().
    size_t push(const float* inL, const float* inR, size_t numFrames) noexcept;

    // RT playback thread: resamples up to numFrames stereo frames using 4-point
    // Hermite interpolation and a PI fill-level controller (ratio clamped to
    // [0.995, 1.005]). Zero-fills missing frames and increments underrunCount()
    // if fewer than 4 frames remain in the ring. Returns number of resampled frames.
    size_t pop(float* outL, float* outR, size_t numFrames) noexcept;

    size_t availableFrames() const noexcept;
    size_t capacityFrames() const noexcept { return capacityFrames_; }
    size_t targetFillFrames() const noexcept { return targetFillFrames_; }
    uint64_t underrunCount() const noexcept;
    uint64_t overrunCount() const noexcept;
    double currentRatio() const noexcept;

private:
    static size_t nextPowerOfTwo(size_t value) noexcept;
    static float hermite4(float y0, float y1, float y2, float y3, float t) noexcept;

    size_t capacityFrames_ = 0;
    size_t mask_ = 0;
    size_t targetFillFrames_ = kDefaultTargetFillFrames;

    std::vector<float> ringL_;
    std::vector<float> ringR_;

    alignas(64) std::atomic<size_t> writePos_{0};
    alignas(64) std::atomic<size_t> readPos_{0};

    // Owned exclusively by the pop() consumer thread.
    double phase_ = 0.0;
    double integral_ = 0.0;

    std::atomic<double> currentRatio_{1.0};
    std::atomic<uint64_t> underrunCount_{0};
    std::atomic<uint64_t> overrunCount_{0};
};

} // namespace looper_core
