#pragma once

#include "looper_core/LooperEngine.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>
#include <vector>

namespace tusb_looper {

struct UsbfsDuplexConfig {
    int fd = -1;
    int inEndpoint = 0x84;
    int inMaxPacketSize = 56;
    int inSubslotSize = 4;
    int inBitResolution = 24;
    int inChannels = 2;
    int outEndpoint = 0x03;
    int outMaxPacketSize = 56;
    int outSubslotSize = 4;
    int outBitResolution = 24;
    int outChannels = 2;
    int sampleRate = 44100;
};

struct UsbfsDuplexStats {
    uint64_t urbsInReaped = 0;
    uint64_t urbsOutReaped = 0;
    uint64_t packetsError = 0;
    uint64_t framesCaptured = 0;
    uint64_t framesPlayed = 0;
    int32_t lastErrno = 0;
    bool running = false;
};

class UsbfsIsoDuplex {
public:
    static constexpr int kNumInUrbs = 8;
    static constexpr int kNumOutUrbs = 4;
    static constexpr int kPacketsPerUrb = 32;
    static constexpr size_t kOutFifoCapacity = 8192;
    static constexpr size_t kPktLenFifoCapacity = 1024;

    UsbfsIsoDuplex() = default;
    ~UsbfsIsoDuplex();

    UsbfsIsoDuplex(const UsbfsIsoDuplex&) = delete;
    UsbfsIsoDuplex& operator=(const UsbfsIsoDuplex&) = delete;

    bool start(const UsbfsDuplexConfig& cfg, looper_core::LooperEngine* engine);
    void stop();
    UsbfsDuplexStats getStats() const;

private:
    struct StartupSync;

    void ioLoop(StartupSync* sync);
    int decodePacket(const uint8_t* data, uint32_t actualLength, float* dstL, float* dstR) noexcept;
    void encodePacket(const float* srcL, const float* srcR, int numFrames, uint8_t* dst) noexcept;

    void pushAudioFifo(const float* srcL, const float* srcR, size_t count) noexcept;
    void popAudioFifo(float* dstL, float* dstR, size_t count) noexcept;
    void pushPktLenFifo(int len) noexcept;
    bool popPktLenFifo(int& len) noexcept;

    UsbfsDuplexConfig cfg_{};
    looper_core::LooperEngine* engine_ = nullptr;

    std::vector<std::vector<uint8_t>> inUrbStorage_;
    std::vector<std::vector<uint8_t>> inDataBuffers_;
    std::vector<std::vector<uint8_t>> outUrbStorage_;
    std::vector<std::vector<uint8_t>> outDataBuffers_;

    std::vector<float> inL_;
    std::vector<float> inR_;
    std::vector<float> outL_;
    std::vector<float> outR_;

    std::vector<float> fifoL_;
    std::vector<float> fifoR_;
    size_t fifoHead_ = 0;
    size_t fifoTail_ = 0;
    size_t fifoCount_ = 0;

    std::vector<int> pktLenFifo_;
    size_t pktHead_ = 0;
    size_t pktTail_ = 0;
    size_t pktCount_ = 0;

    int bresenhamAcc_ = 0;

    std::thread ioThread_;
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> urbsInReaped_{0};
    std::atomic<uint64_t> urbsOutReaped_{0};
    std::atomic<uint64_t> packetsError_{0};
    std::atomic<uint64_t> framesCaptured_{0};
    std::atomic<uint64_t> framesPlayed_{0};
    std::atomic<int32_t> lastErrno_{0};
};

} // namespace tusb_looper
