#pragma once

#include <cmath>
#include <cstdint>

namespace looper_core {

enum class RampType : uint8_t {
    Linear = 0,
    Exponential
};

class SmoothedParam {
public:
    using RampType = looper_core::RampType;

    explicit SmoothedParam(RampType rampType = RampType::Linear,
                           double sampleRate = 44100.0,
                           float smoothingTimeMs = 20.0f) noexcept
        : rampType_(rampType),
          sampleRate_(sampleRate > 0.0 ? sampleRate : 44100.0),
          smoothingTimeMs_(smoothingTimeMs > 0.0f ? smoothingTimeMs : 0.0f) {
        recomputeCoefficients();
    }

    void setSampleRate(double sr) noexcept {
        if (sr <= 0.0) {
            return;
        }
        sampleRate_ = sr;
        recomputeCoefficients();
    }

    void setSmoothingTimeMs(float ms) noexcept {
        smoothingTimeMs_ = ms > 0.0f ? ms : 0.0f;
        recomputeCoefficients();
    }

    void reset(float value) noexcept {
        current_ = value;
        target_ = value;
        stepDelta_ = 0.0f;
        stepsRemaining_ = 0;
        smoothing_ = false;
    }

    void setTarget(float target) noexcept {
        if (target == target_) {
            return;
        }
        target_ = target;

        if (stepsTotal_ == 0) {
            current_ = target_;
            stepDelta_ = 0.0f;
            stepsRemaining_ = 0;
            smoothing_ = false;
            return;
        }

        if (rampType_ == RampType::Linear) {
            stepsRemaining_ = stepsTotal_;
            stepDelta_ = (target_ - current_) / static_cast<float>(stepsTotal_);
            smoothing_ = true;
        } else {
            smoothing_ = true;
        }
    }

    float next() noexcept {
        if (!smoothing_) {
            return current_;
        }

        if (rampType_ == RampType::Linear) {
            if (stepsRemaining_ <= 1) {
                current_ = target_;
                stepsRemaining_ = 0;
                stepDelta_ = 0.0f;
                smoothing_ = false;
            } else {
                --stepsRemaining_;
                current_ += stepDelta_;
            }
            return current_;
        }

        current_ += expCoeff_ * (target_ - current_);
        const float tol = 1e-6f * (1.0f + std::abs(target_));
        if (std::abs(target_ - current_) <= tol) {
            current_ = target_;
            smoothing_ = false;
        }
        return current_;
    }

    float current() const noexcept {
        return current_;
    }

    bool isSmoothing() const noexcept {
        return smoothing_;
    }

private:
    void recomputeCoefficients() noexcept {
        const double samples = (static_cast<double>(smoothingTimeMs_) * 0.001) * sampleRate_;
        if (samples <= 0.0) {
            stepsTotal_ = 0;
            expCoeff_ = 1.0f;
            return;
        }

        const double rounded = std::round(samples);
        stepsTotal_ = rounded >= 1.0 ? static_cast<uint32_t>(rounded) : 1u;
        // Reach ~99.3% of target (5 time constants) within smoothingTimeMs_.
        expCoeff_ = static_cast<float>(1.0 - std::exp(-5.0 / samples));
        if (expCoeff_ > 1.0f) {
            expCoeff_ = 1.0f;
        }
    }

    RampType rampType_ = RampType::Linear;
    double sampleRate_ = 44100.0;
    float smoothingTimeMs_ = 20.0f;
    float current_ = 0.0f;
    float target_ = 0.0f;
    float stepDelta_ = 0.0f;
    float expCoeff_ = 1.0f;
    uint32_t stepsTotal_ = 0;
    uint32_t stepsRemaining_ = 0;
    bool smoothing_ = false;
};

} // namespace looper_core
