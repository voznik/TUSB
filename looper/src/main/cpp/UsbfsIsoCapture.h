#pragma once

#include "looper_core/DriftCompensator.h"

#include <atomic>
#include <cstdint>
#include <thread>
#include <vector>

namespace tusb_looper {

struct UsbfsCaptureConfig {
    int fd = -1;
    int endpointAddress = 0x84;
    int maxPacketSize = 56;
    int subslotSize = 3;
    int bitResolution = 24;
    int channels = 2;
    int sampleRate = 44100;
};

struct UsbfsCaptureStats {
    uint64_t urbsReaped = 0;
    uint64_t packetsOk = 0;
    uint64_t packetsError = 0;
    uint64_t framesCaptured = 0;
    int32_t lastErrno = 0;
    float peakL = 0.0f;
    float peakR = 0.0f;
    bool running = false;
};

class UsbfsIsoCapture {
public:
    static constexpr int kNumUrbs = 8;
    static constexpr int kPacketsPerUrb = 32;

    UsbfsIsoCapture() = default;
    ~UsbfsIsoCapture();

    UsbfsIsoCapture(const UsbfsIsoCapture&) = delete;
    UsbfsIsoCapture& operator=(const UsbfsIsoCapture&) = delete;

    bool start(const UsbfsCaptureConfig& config, looper_core::DriftCompensator* sink);
    void stop();
    UsbfsCaptureStats getStats() const;

private:
    void captureLoop(struct StartupSync* sync);
    void decodePacket(const uint8_t* data, uint32_t actualLength) noexcept;

    UsbfsCaptureConfig config_{};
    looper_core::DriftCompensator* sink_ = nullptr;

    std::vector<std::vector<uint8_t>> urbStorage_;
    std::vector<std::vector<uint8_t>> dataBuffers_;
    std::vector<float> capL_;
    std::vector<float> capR_;

    std::thread captureThread_;
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> urbsReaped_{0};
    std::atomic<uint64_t> packetsOk_{0};
    std::atomic<uint64_t> packetsError_{0};
    std::atomic<uint64_t> framesCaptured_{0};
    std::atomic<int32_t> lastErrno_{0};
    std::atomic<float> peakL_{0.0f};
    std::atomic<float> peakR_{0.0f};
};

} // namespace tusb_looper
