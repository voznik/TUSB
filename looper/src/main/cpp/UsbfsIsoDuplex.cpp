#include "UsbfsIsoDuplex.h"

#include <android/log.h>
#include <linux/usbdevice_fs.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/resource.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>

namespace tusb_looper {

namespace {

constexpr const char* kLogTag = "UsbfsDuplex";
constexpr float kInv24Bit = 1.0f / 8388608.0f;
constexpr float kInv32Bit = 1.0f / 2147483648.0f;
constexpr float kInv16Bit = 1.0f / 32768.0f;

inline float clampSample(float v) noexcept {
    if (v > 1.0f) return 1.0f;
    if (v < -1.0f) return -1.0f;
    return v;
}

inline int nextBresenhamFrames(int sampleRate, int maxFramesPerPkt, int& acc) noexcept {
    const int base = sampleRate / 8000;
    const int rem = sampleRate % 8000;
    acc += rem;
    int frames = base;
    if (acc >= 8000) {
        acc -= 8000;
        ++frames;
    }
    return std::min(frames, maxFramesPerPkt);
}

} // namespace

struct UsbfsIsoDuplex::StartupSync {
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    bool ok = false;
};

UsbfsIsoDuplex::~UsbfsIsoDuplex() {
    stop();
}

bool UsbfsIsoDuplex::start(const UsbfsDuplexConfig& cfg, looper_core::LooperEngine* engine) {
    stop();

    const int inFrameBytes = cfg.inChannels * cfg.inSubslotSize;
    const int outFrameBytes = cfg.outChannels * cfg.outSubslotSize;
    if (cfg.fd < 0 || engine == nullptr ||
        cfg.inMaxPacketSize <= 0 || cfg.outMaxPacketSize <= 0 ||
        (cfg.inChannels != 1 && cfg.inChannels != 2) ||
        (cfg.outChannels != 1 && cfg.outChannels != 2) ||
        (cfg.inSubslotSize != 2 && cfg.inSubslotSize != 3 && cfg.inSubslotSize != 4) ||
        (cfg.outSubslotSize != 2 && cfg.outSubslotSize != 3 && cfg.outSubslotSize != 4) ||
        cfg.sampleRate <= 0 ||
        inFrameBytes <= 0 || outFrameBytes <= 0 ||
        cfg.inMaxPacketSize < inFrameBytes || cfg.outMaxPacketSize < outFrameBytes) {
        lastErrno_.store(EINVAL, std::memory_order_release);
        return false;
    }

    cfg_ = cfg;
    engine_ = engine;

    urbsInReaped_.store(0, std::memory_order_relaxed);
    urbsOutReaped_.store(0, std::memory_order_relaxed);
    packetsError_.store(0, std::memory_order_relaxed);
    framesCaptured_.store(0, std::memory_order_relaxed);
    framesPlayed_.store(0, std::memory_order_relaxed);
    lastErrno_.store(0, std::memory_order_release);

    const size_t urbSize = sizeof(usbdevfs_urb) +
                           static_cast<size_t>(kPacketsPerUrb) * sizeof(usbdevfs_iso_packet_desc);
    const size_t inDataBufSize = static_cast<size_t>(kPacketsPerUrb) *
                                  static_cast<size_t>(cfg_.inMaxPacketSize);
    const size_t outDataBufSize = static_cast<size_t>(kPacketsPerUrb) *
                                   static_cast<size_t>(cfg_.outMaxPacketSize);

    const int maxInFramesPerPkt = cfg_.inMaxPacketSize / inFrameBytes;
    const int maxOutFramesPerPkt = cfg_.outMaxPacketSize / outFrameBytes;
    const size_t maxScratchFrames = static_cast<size_t>(kPacketsPerUrb) *
                                    static_cast<size_t>(std::max(maxInFramesPerPkt, maxOutFramesPerPkt));

    inUrbStorage_.assign(kNumInUrbs, std::vector<uint8_t>(urbSize, 0));
    inDataBuffers_.assign(kNumInUrbs, std::vector<uint8_t>(inDataBufSize, 0));
    outUrbStorage_.assign(kNumOutUrbs, std::vector<uint8_t>(urbSize, 0));
    outDataBuffers_.assign(kNumOutUrbs, std::vector<uint8_t>(outDataBufSize, 0));

    inL_.assign(maxScratchFrames, 0.0f);
    inR_.assign(maxScratchFrames, 0.0f);
    outL_.assign(maxScratchFrames, 0.0f);
    outR_.assign(maxScratchFrames, 0.0f);

    fifoL_.assign(kOutFifoCapacity, 0.0f);
    fifoR_.assign(kOutFifoCapacity, 0.0f);
    fifoHead_ = 0;
    fifoTail_ = 0;
    fifoCount_ = 0;

    pktLenFifo_.assign(kPktLenFifoCapacity, 0);
    pktHead_ = 0;
    pktTail_ = 0;
    pktCount_ = 0;

    bresenhamAcc_ = 0;

    for (int u = 0; u < kNumInUrbs; ++u) {
        auto* urb = reinterpret_cast<usbdevfs_urb*>(inUrbStorage_[u].data());
        urb->type = USBDEVFS_URB_TYPE_ISO;
        urb->endpoint = static_cast<unsigned char>(cfg_.inEndpoint);
        urb->flags = USBDEVFS_URB_ISO_ASAP;
        urb->buffer = inDataBuffers_[u].data();
        urb->buffer_length = static_cast<int>(inDataBuffers_[u].size());
        urb->number_of_packets = kPacketsPerUrb;
        for (int p = 0; p < kPacketsPerUrb; ++p) {
            urb->iso_frame_desc[p].length = static_cast<unsigned int>(cfg_.inMaxPacketSize);
        }
    }

    for (int u = 0; u < kNumOutUrbs; ++u) {
        auto* urb = reinterpret_cast<usbdevfs_urb*>(outUrbStorage_[u].data());
        urb->type = USBDEVFS_URB_TYPE_ISO;
        urb->endpoint = static_cast<unsigned char>(cfg_.outEndpoint);
        urb->flags = USBDEVFS_URB_ISO_ASAP;
        urb->buffer = outDataBuffers_[u].data();
        urb->number_of_packets = kPacketsPerUrb;
        int totalBytes = 0;
        for (int p = 0; p < kPacketsPerUrb; ++p) {
            const int numFrames = nextBresenhamFrames(cfg_.sampleRate, maxOutFramesPerPkt, bresenhamAcc_);
            const int pktBytes = numFrames * outFrameBytes;
            urb->iso_frame_desc[p].length = static_cast<unsigned int>(pktBytes);
            totalBytes += pktBytes;
        }
        urb->buffer_length = totalBytes;
    }

    StartupSync sync;
    running_.store(true, std::memory_order_release);
    ioThread_ = std::thread(&UsbfsIsoDuplex::ioLoop, this, &sync);

    {
        std::unique_lock<std::mutex> lock(sync.mutex);
        sync.cv.wait(lock, [&sync]() { return sync.done; });
    }

    if (!sync.ok) {
        if (ioThread_.joinable()) {
            ioThread_.join();
        }
        return false;
    }

    return true;
}

void UsbfsIsoDuplex::stop() {
    running_.store(false, std::memory_order_release);
    if (ioThread_.joinable()) {
        ioThread_.join();
    }
}

UsbfsDuplexStats UsbfsIsoDuplex::getStats() const {
    UsbfsDuplexStats stats{};
    stats.urbsInReaped = urbsInReaped_.load(std::memory_order_relaxed);
    stats.urbsOutReaped = urbsOutReaped_.load(std::memory_order_relaxed);
    stats.packetsError = packetsError_.load(std::memory_order_relaxed);
    stats.framesCaptured = framesCaptured_.load(std::memory_order_relaxed);
    stats.framesPlayed = framesPlayed_.load(std::memory_order_relaxed);
    stats.lastErrno = lastErrno_.load(std::memory_order_acquire);
    stats.running = running_.load(std::memory_order_acquire);
    return stats;
}

void UsbfsIsoDuplex::ioLoop(StartupSync* sync) {
    (void)setpriority(PRIO_PROCESS, 0, -19);

    int submittedIn = 0;
    int submittedOut = 0;
    bool submitFailed = false;
    int submitErr = 0;

    for (int i = 0; i < kNumInUrbs; ++i) {
        auto* urb = reinterpret_cast<usbdevfs_urb*>(inUrbStorage_[i].data());
        if (ioctl(cfg_.fd, USBDEVFS_SUBMITURB, urb) < 0) {
            submitErr = errno;
            submitFailed = true;
            __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                "IN USBDEVFS_SUBMITURB[%d] failed: errno=%d (%s)",
                                i, submitErr, std::strerror(submitErr));
            break;
        }
        ++submittedIn;
    }

    if (!submitFailed) {
        for (int i = 0; i < kNumOutUrbs; ++i) {
            auto* urb = reinterpret_cast<usbdevfs_urb*>(outUrbStorage_[i].data());
            if (ioctl(cfg_.fd, USBDEVFS_SUBMITURB, urb) < 0) {
                submitErr = errno;
                submitFailed = true;
                __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                    "OUT USBDEVFS_SUBMITURB[%d] failed: errno=%d (%s)",
                                    i, submitErr, std::strerror(submitErr));
                break;
            }
            ++submittedOut;
        }
    }

    if (submitFailed) {
        lastErrno_.store(submitErr, std::memory_order_release);
        for (int j = 0; j < submittedIn; ++j) {
            auto* prev = reinterpret_cast<usbdevfs_urb*>(inUrbStorage_[j].data());
            ioctl(cfg_.fd, USBDEVFS_DISCARDURB, prev);
        }
        for (int j = 0; j < submittedOut; ++j) {
            auto* prev = reinterpret_cast<usbdevfs_urb*>(outUrbStorage_[j].data());
            ioctl(cfg_.fd, USBDEVFS_DISCARDURB, prev);
        }
        usbdevfs_urb* reaped = nullptr;
        while (ioctl(cfg_.fd, USBDEVFS_REAPURBNDELAY, &reaped) == 0) {
        }
        running_.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(sync->mutex);
            sync->ok = false;
            sync->done = true;
        }
        sync->cv.notify_one();
        return;
    }

    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                        "started fd=%d inEp=0x%02X(maxPkt=%d,sub=%d,bits=%d,ch=%d) "
                        "outEp=0x%02X(maxPkt=%d,sub=%d,bits=%d,ch=%d) sr=%d",
                        cfg_.fd, cfg_.inEndpoint, cfg_.inMaxPacketSize, cfg_.inSubslotSize,
                        cfg_.inBitResolution, cfg_.inChannels,
                        cfg_.outEndpoint, cfg_.outMaxPacketSize, cfg_.outSubslotSize,
                        cfg_.outBitResolution, cfg_.outChannels, cfg_.sampleRate);

    {
        std::lock_guard<std::mutex> lock(sync->mutex);
        sync->ok = true;
        sync->done = true;
    }
    sync->cv.notify_one();

    bool loggedFirstInUrb = false;
    bool loggedFirstOutUrb = false;

    const int outFrameBytes = cfg_.outChannels * cfg_.outSubslotSize;
    const int maxOutFramesPerPkt = cfg_.outMaxPacketSize / outFrameBytes;
    const unsigned char inEpByte = static_cast<unsigned char>(cfg_.inEndpoint);
    const unsigned char outEpByte = static_cast<unsigned char>(cfg_.outEndpoint);

    while (running_.load(std::memory_order_acquire)) {
        struct pollfd pfd{};
        pfd.fd = cfg_.fd;
        pfd.events = POLLOUT | POLLERR | POLLHUP;

        const int pr = poll(&pfd, 1, 50);
        if (pr < 0) {
            const int err = errno;
            if (err == EINTR) {
                continue;
            }
            lastErrno_.store(err, std::memory_order_release);
            __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                "poll failed: errno=%d (%s)", err, std::strerror(err));
            running_.store(false, std::memory_order_release);
            break;
        }
        if (pr == 0) {
            continue;
        }

        usbdevfs_urb* reaped = nullptr;
        while (ioctl(cfg_.fd, USBDEVFS_REAPURBNDELAY, &reaped) == 0) {
            if (reaped == nullptr) {
                continue;
            }

            if (reaped->endpoint == inEpByte) {
                urbsInReaped_.fetch_add(1, std::memory_order_relaxed);
                const auto* base = static_cast<const uint8_t*>(reaped->buffer);

                if (!loggedFirstInUrb) {
                    loggedFirstInUrb = true;
                    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                                        "first IN URB: status=%d errCnt=%d pkts=%d",
                                        reaped->status, reaped->error_count,
                                        reaped->number_of_packets);
                }

                int totalFrames = 0;
                for (int p = 0; p < reaped->number_of_packets; ++p) {
                    const auto& pkt = reaped->iso_frame_desc[p];
                    if (pkt.status == 0 && pkt.actual_length > 0) {
                        const uint8_t* pktData =
                            base + static_cast<size_t>(p) * static_cast<size_t>(cfg_.inMaxPacketSize);
                        const int frames = decodePacket(pktData, pkt.actual_length,
                                                        inL_.data() + totalFrames,
                                                        inR_.data() + totalFrames);
                        if (frames > 0) {
                            totalFrames += frames;
                            pushPktLenFifo(frames);
                        }
                    } else if (pkt.status != 0) {
                        packetsError_.fetch_add(1, std::memory_order_relaxed);
                    }
                    reaped->iso_frame_desc[p].actual_length = 0;
                    reaped->iso_frame_desc[p].status = 0;
                }
                reaped->actual_length = 0;
                reaped->error_count = 0;
                reaped->status = 0;

                if (totalFrames > 0) {
                    engine_->process(inL_.data(), inR_.data(),
                                     outL_.data(), outR_.data(),
                                     static_cast<size_t>(totalFrames));
                    pushAudioFifo(outL_.data(), outR_.data(), static_cast<size_t>(totalFrames));
                    framesCaptured_.fetch_add(static_cast<uint64_t>(totalFrames),
                                              std::memory_order_relaxed);
                }

                if (running_.load(std::memory_order_acquire)) {
                    if (ioctl(cfg_.fd, USBDEVFS_SUBMITURB, reaped) < 0) {
                        const int err = errno;
                        lastErrno_.store(err, std::memory_order_release);
                        __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                            "resubmit IN USBDEVFS_SUBMITURB failed: errno=%d (%s)",
                                            err, std::strerror(err));
                        running_.store(false, std::memory_order_release);
                        break;
                    }
                }
            } else if (reaped->endpoint == outEpByte) {
                urbsOutReaped_.fetch_add(1, std::memory_order_relaxed);
                auto* base = static_cast<uint8_t*>(reaped->buffer);

                if (!loggedFirstOutUrb) {
                    loggedFirstOutUrb = true;
                    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                                        "first OUT URB: status=%d errCnt=%d pkts=%d",
                                        reaped->status, reaped->error_count,
                                        reaped->number_of_packets);
                }

                int offset = 0;
                int totalOutFrames = 0;
                for (int p = 0; p < kPacketsPerUrb; ++p) {
                    int numFrames = 0;
                    if (popPktLenFifo(numFrames)) {
                        numFrames = std::clamp(numFrames, 0, maxOutFramesPerPkt);
                    } else {
                        numFrames = nextBresenhamFrames(cfg_.sampleRate, maxOutFramesPerPkt, bresenhamAcc_);
                    }

                    if (numFrames > 0) {
                        popAudioFifo(outL_.data(), outR_.data(), static_cast<size_t>(numFrames));
                        encodePacket(outL_.data(), outR_.data(), numFrames, base + offset);
                    }

                    const int pktBytes = numFrames * outFrameBytes;
                    reaped->iso_frame_desc[p].length = static_cast<unsigned int>(pktBytes);
                    reaped->iso_frame_desc[p].actual_length = 0;
                    reaped->iso_frame_desc[p].status = 0;
                    offset += pktBytes;
                    totalOutFrames += numFrames;
                }

                reaped->buffer_length = offset;
                reaped->actual_length = 0;
                reaped->error_count = 0;
                reaped->status = 0;
                framesPlayed_.fetch_add(static_cast<uint64_t>(totalOutFrames),
                                        std::memory_order_relaxed);

                if (running_.load(std::memory_order_acquire)) {
                    if (ioctl(cfg_.fd, USBDEVFS_SUBMITURB, reaped) < 0) {
                        const int err = errno;
                        lastErrno_.store(err, std::memory_order_release);
                        __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                            "resubmit OUT USBDEVFS_SUBMITURB failed: errno=%d (%s)",
                                            err, std::strerror(err));
                        running_.store(false, std::memory_order_release);
                        break;
                    }
                }
            }
        }

        const int reapErr = errno;
        if (reapErr != EAGAIN && reapErr != EWOULDBLOCK &&
            (reapErr == ENODEV || reapErr == ESHUTDOWN || reapErr == EBADF)) {
            lastErrno_.store(reapErr, std::memory_order_release);
            __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                "USBDEVFS_REAPURBNDELAY fatal: errno=%d (%s)",
                                reapErr, std::strerror(reapErr));
            running_.store(false, std::memory_order_release);
            break;
        }
    }

    for (int i = 0; i < kNumInUrbs; ++i) {
        auto* urb = reinterpret_cast<usbdevfs_urb*>(inUrbStorage_[i].data());
        ioctl(cfg_.fd, USBDEVFS_DISCARDURB, urb);
    }
    for (int i = 0; i < kNumOutUrbs; ++i) {
        auto* urb = reinterpret_cast<usbdevfs_urb*>(outUrbStorage_[i].data());
        ioctl(cfg_.fd, USBDEVFS_DISCARDURB, urb);
    }
    usbdevfs_urb* reaped = nullptr;
    while (ioctl(cfg_.fd, USBDEVFS_REAPURBNDELAY, &reaped) == 0) {
    }
}

int UsbfsIsoDuplex::decodePacket(const uint8_t* data,
                                 uint32_t actualLength,
                                 float* dstL,
                                 float* dstR) noexcept {
    const int channels = cfg_.inChannels;
    const int subslot = cfg_.inSubslotSize;
    const int frameBytes = channels * subslot;
    if (frameBytes <= 0) {
        return 0;
    }

    const uint32_t maxBytes = std::min(actualLength, static_cast<uint32_t>(cfg_.inMaxPacketSize));
    const int numFrames = static_cast<int>(maxBytes) / frameBytes;
    if (numFrames <= 0) {
        return 0;
    }

    const uint8_t* ptr = data;
    for (int i = 0; i < numFrames; ++i) {
        float sampleL = 0.0f;
        float sampleR = 0.0f;

        if (subslot == 4) {
            const int32_t rawL = static_cast<int32_t>(
                static_cast<uint32_t>(ptr[0]) |
                (static_cast<uint32_t>(ptr[1]) << 8) |
                (static_cast<uint32_t>(ptr[2]) << 16) |
                (static_cast<uint32_t>(ptr[3]) << 24));
            sampleL = static_cast<float>(rawL) * kInv32Bit;
            ptr += 4;
            if (channels == 2) {
                const int32_t rawR = static_cast<int32_t>(
                    static_cast<uint32_t>(ptr[0]) |
                    (static_cast<uint32_t>(ptr[1]) << 8) |
                    (static_cast<uint32_t>(ptr[2]) << 16) |
                    (static_cast<uint32_t>(ptr[3]) << 24));
                sampleR = static_cast<float>(rawR) * kInv32Bit;
                ptr += 4;
            } else {
                sampleR = sampleL;
            }
        } else if (subslot == 3) {
            const int32_t rawL = static_cast<int32_t>(ptr[0]) |
                                 (static_cast<int32_t>(ptr[1]) << 8) |
                                 (static_cast<int32_t>(static_cast<int8_t>(ptr[2])) << 16);
            sampleL = static_cast<float>(rawL) * kInv24Bit;
            ptr += 3;
            if (channels == 2) {
                const int32_t rawR = static_cast<int32_t>(ptr[0]) |
                                     (static_cast<int32_t>(ptr[1]) << 8) |
                                     (static_cast<int32_t>(static_cast<int8_t>(ptr[2])) << 16);
                sampleR = static_cast<float>(rawR) * kInv24Bit;
                ptr += 3;
            } else {
                sampleR = sampleL;
            }
        } else { // subslot == 2
            const int16_t rawL = static_cast<int16_t>(
                static_cast<uint16_t>(ptr[0]) |
                (static_cast<uint16_t>(ptr[1]) << 8));
            sampleL = static_cast<float>(rawL) * kInv16Bit;
            ptr += 2;
            if (channels == 2) {
                const int16_t rawR = static_cast<int16_t>(
                    static_cast<uint16_t>(ptr[0]) |
                    (static_cast<uint16_t>(ptr[1]) << 8));
                sampleR = static_cast<float>(rawR) * kInv16Bit;
                ptr += 2;
            } else {
                sampleR = sampleL;
            }
        }

        dstL[i] = sampleL;
        dstR[i] = sampleR;
    }

    return numFrames;
}

void UsbfsIsoDuplex::encodePacket(const float* srcL,
                                  const float* srcR,
                                  int numFrames,
                                  uint8_t* dst) noexcept {
    const int channels = cfg_.outChannels;
    const int subslot = cfg_.outSubslotSize;
    uint8_t* ptr = dst;

    for (int i = 0; i < numFrames; ++i) {
        const float l = clampSample(srcL[i]);
        const float r = (channels == 2) ? clampSample(srcR[i]) : clampSample(0.5f * (srcL[i] + srcR[i]));
        const float ch0 = (channels == 2) ? l : r;

        if (subslot == 4) {
            const int32_t v0 = static_cast<int32_t>(
                std::llrint(static_cast<double>(ch0) * 2147483647.0));
            ptr[0] = static_cast<uint8_t>(v0 & 0xFF);
            ptr[1] = static_cast<uint8_t>((v0 >> 8) & 0xFF);
            ptr[2] = static_cast<uint8_t>((v0 >> 16) & 0xFF);
            ptr[3] = static_cast<uint8_t>((v0 >> 24) & 0xFF);
            ptr += 4;
            if (channels == 2) {
                const int32_t v1 = static_cast<int32_t>(
                    std::llrint(static_cast<double>(r) * 2147483647.0));
                ptr[0] = static_cast<uint8_t>(v1 & 0xFF);
                ptr[1] = static_cast<uint8_t>((v1 >> 8) & 0xFF);
                ptr[2] = static_cast<uint8_t>((v1 >> 16) & 0xFF);
                ptr[3] = static_cast<uint8_t>((v1 >> 24) & 0xFF);
                ptr += 4;
            }
        } else if (subslot == 3) {
            const int32_t v0 = std::clamp(
                static_cast<int32_t>(std::lrintf(ch0 * 8388607.0f)), -8388608, 8388607);
            ptr[0] = static_cast<uint8_t>(v0 & 0xFF);
            ptr[1] = static_cast<uint8_t>((v0 >> 8) & 0xFF);
            ptr[2] = static_cast<uint8_t>((v0 >> 16) & 0xFF);
            ptr += 3;
            if (channels == 2) {
                const int32_t v1 = std::clamp(
                    static_cast<int32_t>(std::lrintf(r * 8388607.0f)), -8388608, 8388607);
                ptr[0] = static_cast<uint8_t>(v1 & 0xFF);
                ptr[1] = static_cast<uint8_t>((v1 >> 8) & 0xFF);
                ptr[2] = static_cast<uint8_t>((v1 >> 16) & 0xFF);
                ptr += 3;
            }
        } else { // subslot == 2
            const int16_t v0 = static_cast<int16_t>(std::lrintf(ch0 * 32767.0f));
            ptr[0] = static_cast<uint8_t>(v0 & 0xFF);
            ptr[1] = static_cast<uint8_t>((v0 >> 8) & 0xFF);
            ptr += 2;
            if (channels == 2) {
                const int16_t v1 = static_cast<int16_t>(std::lrintf(r * 32767.0f));
                ptr[0] = static_cast<uint8_t>(v1 & 0xFF);
                ptr[1] = static_cast<uint8_t>((v1 >> 8) & 0xFF);
                ptr += 2;
            }
        }
    }
}

void UsbfsIsoDuplex::pushAudioFifo(const float* srcL, const float* srcR, size_t count) noexcept {
    constexpr size_t kMask = kOutFifoCapacity - 1;
    if (count >= kOutFifoCapacity) {
        const size_t skip = count - kOutFifoCapacity;
        srcL += skip;
        srcR += skip;
        count = kOutFifoCapacity;
        fifoHead_ = 0;
        fifoTail_ = 0;
        fifoCount_ = 0;
    } else if (fifoCount_ + count > kOutFifoCapacity) {
        const size_t drop = (fifoCount_ + count) - kOutFifoCapacity;
        fifoTail_ = (fifoTail_ + drop) & kMask;
        fifoCount_ -= drop;
    }

    for (size_t i = 0; i < count; ++i) {
        fifoL_[fifoHead_] = srcL[i];
        fifoR_[fifoHead_] = srcR[i];
        fifoHead_ = (fifoHead_ + 1) & kMask;
    }
    fifoCount_ += count;
}

void UsbfsIsoDuplex::popAudioFifo(float* dstL, float* dstR, size_t count) noexcept {
    constexpr size_t kMask = kOutFifoCapacity - 1;
    const size_t avail = std::min(count, fifoCount_);
    for (size_t i = 0; i < avail; ++i) {
        dstL[i] = fifoL_[fifoTail_];
        dstR[i] = fifoR_[fifoTail_];
        fifoTail_ = (fifoTail_ + 1) & kMask;
    }
    fifoCount_ -= avail;
    if (avail < count) {
        const size_t rem = count - avail;
        std::memset(dstL + avail, 0, rem * sizeof(float));
        std::memset(dstR + avail, 0, rem * sizeof(float));
    }
}

void UsbfsIsoDuplex::pushPktLenFifo(int len) noexcept {
    constexpr size_t kMask = kPktLenFifoCapacity - 1;
    if (pktCount_ == kPktLenFifoCapacity) {
        pktTail_ = (pktTail_ + 1) & kMask;
        --pktCount_;
    }
    pktLenFifo_[pktHead_] = len;
    pktHead_ = (pktHead_ + 1) & kMask;
    ++pktCount_;
}

bool UsbfsIsoDuplex::popPktLenFifo(int& len) noexcept {
    if (pktCount_ == 0) {
        return false;
    }
    constexpr size_t kMask = kPktLenFifoCapacity - 1;
    len = pktLenFifo_[pktTail_];
    pktTail_ = (pktTail_ + 1) & kMask;
    --pktCount_;
    return true;
}

} // namespace tusb_looper
