#include "looper_core/DriftCompensator.h"

#include <algorithm>

namespace looper_core {

namespace {
// Critically damped PI gains in output-frame time:
// wn = 1e-4 rad/frame (~10,000-frame time constant), zeta = 1.0.
constexpr double kKp = 2.0e-4;
constexpr double kKi = 1.0e-8;
constexpr double kMaxIntegral = (DriftCompensator::kMaxRatio - 1.0) / kKi;
} // namespace

DriftCompensator::DriftCompensator(size_t capacityFrames, size_t targetFillFrames) {
    configure(capacityFrames, targetFillFrames);
}

size_t DriftCompensator::nextPowerOfTwo(size_t value) noexcept {
    if (value <= 16) {
        return 16;
    }
    size_t pow2 = 16;
    while (pow2 < value && pow2 <= (SIZE_MAX >> 1)) {
        pow2 <<= 1;
    }
    return pow2;
}

float DriftCompensator::hermite4(float y0, float y1, float y2, float y3, float t) noexcept {
    const float c0 = y1;
    const float c1 = 0.5f * (y2 - y0);
    const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * t + c2) * t + c1) * t + c0;
}

void DriftCompensator::configure(size_t capacityFrames, size_t targetFillFrames) {
    capacityFrames_ = nextPowerOfTwo(capacityFrames);
    mask_ = capacityFrames_ - 1;

    const size_t minTarget = 4;
    const size_t maxTarget = capacityFrames_ - 4;
    targetFillFrames_ = std::clamp(targetFillFrames, minTarget, maxTarget);

    ringL_.assign(capacityFrames_, 0.0f);
    ringR_.assign(capacityFrames_, 0.0f);
    reset();
}

void DriftCompensator::reset() noexcept {
    writePos_.store(0, std::memory_order_relaxed);
    readPos_.store(0, std::memory_order_relaxed);
    phase_ = 0.0;
    integral_ = 0.0;
    currentRatio_.store(1.0, std::memory_order_relaxed);
    underrunCount_.store(0, std::memory_order_relaxed);
    overrunCount_.store(0, std::memory_order_relaxed);
    std::fill(ringL_.begin(), ringL_.end(), 0.0f);
    std::fill(ringR_.begin(), ringR_.end(), 0.0f);
}

size_t DriftCompensator::push(const float* inL, const float* inR, size_t numFrames) noexcept {
    if (numFrames == 0 || (!inL && !inR) || capacityFrames_ == 0) {
        return 0;
    }

    const size_t readPos = readPos_.load(std::memory_order_acquire);
    const size_t writePos = writePos_.load(std::memory_order_relaxed);
    const size_t used = writePos - readPos;
    const size_t freeSpace = (used < capacityFrames_) ? (capacityFrames_ - used) : 0;
    const size_t toWrite = (numFrames <= freeSpace) ? numFrames : freeSpace;

    for (size_t i = 0; i < toWrite; ++i) {
        const size_t idx = (writePos + i) & mask_;
        ringL_[idx] = inL ? inL[i] : 0.0f;
        ringR_[idx] = inR ? inR[i] : 0.0f;
    }

    writePos_.store(writePos + toWrite, std::memory_order_release);
    if (toWrite < numFrames) {
        overrunCount_.fetch_add(1, std::memory_order_relaxed);
    }
    return toWrite;
}

size_t DriftCompensator::pop(float* outL, float* outR, size_t numFrames) noexcept {
    if (numFrames == 0 || (!outL && !outR) || capacityFrames_ == 0) {
        return 0;
    }

    const size_t writePos = writePos_.load(std::memory_order_acquire);
    size_t readPos = readPos_.load(std::memory_order_relaxed);
    double phase = phase_;
    double ratio = currentRatio_.load(std::memory_order_relaxed);
    size_t framesProduced = 0;
    bool underrun = false;

    for (size_t i = 0; i < numFrames; ++i) {
        if (writePos - readPos < 4) {
            underrun = true;
            for (size_t j = i; j < numFrames; ++j) {
                if (outL) {
                    outL[j] = 0.0f;
                }
                if (outR) {
                    outR[j] = 0.0f;
                }
            }
            break;
        }

        const size_t i0 = readPos & mask_;
        const size_t i1 = (readPos + 1) & mask_;
        const size_t i2 = (readPos + 2) & mask_;
        const size_t i3 = (readPos + 3) & mask_;
        const float t = static_cast<float>(phase);

        if (outL) {
            outL[i] = hermite4(ringL_[i0], ringL_[i1], ringL_[i2], ringL_[i3], t);
        }
        if (outR) {
            outR[i] = hermite4(ringR_[i0], ringR_[i1], ringR_[i2], ringR_[i3], t);
        }
        ++framesProduced;

        const double fill = static_cast<double>(writePos - readPos) - phase;
        const double error = fill - static_cast<double>(targetFillFrames_);
        const double pTerm = kKp * error;
        const double nextIntegral = std::clamp(integral_ + error, -kMaxIntegral, kMaxIntegral);
        const double unclamped = 1.0 + pTerm + kKi * nextIntegral;

        // Conditional integration anti-windup when ratio hits clamp bounds.
        if ((unclamped >= kMinRatio && unclamped <= kMaxRatio) ||
            (unclamped > kMaxRatio && error < 0.0) ||
            (unclamped < kMinRatio && error > 0.0)) {
            integral_ = nextIntegral;
        }
        ratio = std::clamp(1.0 + pTerm + kKi * integral_, kMinRatio, kMaxRatio);

        phase += ratio;
        const size_t advance = static_cast<size_t>(phase);
        readPos += advance;
        phase -= static_cast<double>(advance);
    }

    readPos_.store(readPos, std::memory_order_release);
    phase_ = phase;
    currentRatio_.store(ratio, std::memory_order_relaxed);
    if (underrun) {
        underrunCount_.fetch_add(1, std::memory_order_relaxed);
    }
    return framesProduced;
}

size_t DriftCompensator::availableFrames() const noexcept {
    const size_t r = readPos_.load(std::memory_order_acquire);
    const size_t w = writePos_.load(std::memory_order_acquire);
    const size_t diff = w - r;
    return diff <= capacityFrames_ ? diff : capacityFrames_;
}

uint64_t DriftCompensator::underrunCount() const noexcept {
    return underrunCount_.load(std::memory_order_relaxed);
}

uint64_t DriftCompensator::overrunCount() const noexcept {
    return overrunCount_.load(std::memory_order_relaxed);
}

double DriftCompensator::currentRatio() const noexcept {
    return currentRatio_.load(std::memory_order_relaxed);
}

} // namespace looper_core
