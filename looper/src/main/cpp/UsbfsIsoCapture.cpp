#include "UsbfsIsoCapture.h"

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

constexpr const char* kLogTag = "UsbfsIso";
constexpr float kInv24Bit = 1.0f / 8388608.0f;
constexpr float kInv32Bit = 1.0f / 2147483648.0f;
constexpr float kInv16Bit = 1.0f / 32768.0f;

} // namespace

struct StartupSync {
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    bool ok = false;
};

UsbfsIsoCapture::~UsbfsIsoCapture() {
    stop();
}

bool UsbfsIsoCapture::start(const UsbfsCaptureConfig& config, looper_core::DriftCompensator* sink) {
    stop();

    if (config.fd < 0 || sink == nullptr || config.maxPacketSize <= 0 ||
        (config.channels != 1 && config.channels != 2) ||
        (config.subslotSize != 2 && config.subslotSize != 3 && config.subslotSize != 4)) {
        lastErrno_.store(EINVAL, std::memory_order_release);
        return false;
    }

    config_ = config;
    sink_ = sink;

    urbsReaped_.store(0, std::memory_order_relaxed);
    packetsOk_.store(0, std::memory_order_relaxed);
    packetsError_.store(0, std::memory_order_relaxed);
    framesCaptured_.store(0, std::memory_order_relaxed);
    lastErrno_.store(0, std::memory_order_release);
    peakL_.store(0.0f, std::memory_order_relaxed);
    peakR_.store(0.0f, std::memory_order_relaxed);

    const size_t urbSize = sizeof(usbdevfs_urb) +
                           static_cast<size_t>(kPacketsPerUrb) * sizeof(usbdevfs_iso_packet_desc);
    const size_t dataBufSize = static_cast<size_t>(kPacketsPerUrb) *
                               static_cast<size_t>(config_.maxPacketSize);
    const size_t maxFramesPerPacket = static_cast<size_t>(config_.maxPacketSize);

    urbStorage_.assign(kNumUrbs, std::vector<uint8_t>(urbSize, 0));
    dataBuffers_.assign(kNumUrbs, std::vector<uint8_t>(dataBufSize, 0));
    capL_.assign(maxFramesPerPacket, 0.0f);
    capR_.assign(maxFramesPerPacket, 0.0f);

    for (int u = 0; u < kNumUrbs; ++u) {
        auto* urb = reinterpret_cast<usbdevfs_urb*>(urbStorage_[u].data());
        urb->type = USBDEVFS_URB_TYPE_ISO;
        urb->endpoint = static_cast<unsigned char>(config_.endpointAddress);
        urb->flags = USBDEVFS_URB_ISO_ASAP;
        urb->buffer = dataBuffers_[u].data();
        urb->buffer_length = static_cast<int>(dataBuffers_[u].size());
        urb->number_of_packets = kPacketsPerUrb;
        for (int p = 0; p < kPacketsPerUrb; ++p) {
            urb->iso_frame_desc[p].length = static_cast<unsigned int>(config_.maxPacketSize);
        }
    }

    StartupSync sync;
    running_.store(true, std::memory_order_release);
    captureThread_ = std::thread(&UsbfsIsoCapture::captureLoop, this, &sync);

    {
        std::unique_lock<std::mutex> lock(sync.mutex);
        sync.cv.wait(lock, [&sync]() { return sync.done; });
    }

    if (!sync.ok) {
        if (captureThread_.joinable()) {
            captureThread_.join();
        }
        return false;
    }

    return true;
}

void UsbfsIsoCapture::stop() {
    running_.store(false, std::memory_order_release);
    if (captureThread_.joinable()) {
        captureThread_.join();
    }
}

UsbfsCaptureStats UsbfsIsoCapture::getStats() const {
    UsbfsCaptureStats stats{};
    stats.urbsReaped = urbsReaped_.load(std::memory_order_relaxed);
    stats.packetsOk = packetsOk_.load(std::memory_order_relaxed);
    stats.packetsError = packetsError_.load(std::memory_order_relaxed);
    stats.framesCaptured = framesCaptured_.load(std::memory_order_relaxed);
    stats.lastErrno = lastErrno_.load(std::memory_order_acquire);
    stats.peakL = peakL_.load(std::memory_order_relaxed);
    stats.peakR = peakR_.load(std::memory_order_relaxed);
    stats.running = running_.load(std::memory_order_acquire);
    return stats;
}

void UsbfsIsoCapture::captureLoop(StartupSync* sync) {
    (void)setpriority(PRIO_PROCESS, 0, -19);

    int submitted = 0;
    for (int i = 0; i < kNumUrbs; ++i) {
        auto* urb = reinterpret_cast<usbdevfs_urb*>(urbStorage_[i].data());
        if (ioctl(config_.fd, USBDEVFS_SUBMITURB, urb) < 0) {
            const int err = errno;
            lastErrno_.store(err, std::memory_order_release);
            __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                "USBDEVFS_SUBMITURB[%d] failed: errno=%d (%s)",
                                i, err, std::strerror(err));
            for (int j = 0; j < submitted; ++j) {
                auto* prev = reinterpret_cast<usbdevfs_urb*>(urbStorage_[j].data());
                ioctl(config_.fd, USBDEVFS_DISCARDURB, prev);
            }
            usbdevfs_urb* reaped = nullptr;
            while (ioctl(config_.fd, USBDEVFS_REAPURBNDELAY, &reaped) == 0) {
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
        ++submitted;
    }

    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                        "started fd=%d ep=0x%02X maxPkt=%d subslot=%d bits=%d ch=%d submitted=%d",
                        config_.fd, config_.endpointAddress, config_.maxPacketSize,
                        config_.subslotSize, config_.bitResolution, config_.channels, submitted);

    {
        std::lock_guard<std::mutex> lock(sync->mutex);
        sync->ok = true;
        sync->done = true;
    }
    sync->cv.notify_one();

    bool loggedFirstUrb = false;
    bool loggedPollTimeout = false;
    int pollTimeouts = 0;

    while (running_.load(std::memory_order_acquire)) {
        struct pollfd pfd{};
        pfd.fd = config_.fd;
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
            ++pollTimeouts;
            if (!loggedPollTimeout && pollTimeouts >= 10 &&
                urbsReaped_.load(std::memory_order_relaxed) == 0) {
                loggedPollTimeout = true;
                __android_log_print(ANDROID_LOG_WARN, kLogTag,
                                    "poll timeout (%d x 50ms) with 0 URBs reaped (revents=0x%x)",
                                    pollTimeouts, pfd.revents);
            }
            continue;
        }

        usbdevfs_urb* reaped = nullptr;
        while (ioctl(config_.fd, USBDEVFS_REAPURBNDELAY, &reaped) == 0) {
            urbsReaped_.fetch_add(1, std::memory_order_relaxed);
            if (reaped != nullptr) {
                const auto* base = static_cast<const uint8_t*>(reaped->buffer);
                if (!loggedFirstUrb) {
                    loggedFirstUrb = true;
                    int nonZeroPkts = 0;
                    int errPkts = 0;
                    unsigned int firstNonZeroLen = 0;
                    int firstNonZeroIdx = -1;
                    for (int p = 0; p < reaped->number_of_packets; ++p) {
                        if (reaped->iso_frame_desc[p].status != 0) ++errPkts;
                        if (reaped->iso_frame_desc[p].actual_length > 0) {
                            ++nonZeroPkts;
                            if (firstNonZeroIdx < 0) {
                                firstNonZeroIdx = p;
                                firstNonZeroLen = reaped->iso_frame_desc[p].actual_length;
                            }
                        }
                    }
                    __android_log_print(ANDROID_LOG_INFO, kLogTag,
                                        "first URB: status=%d errCnt=%d pkts=%d nonZero=%d errPkts=%d firstNZ=%d(len=%u)",
                                        reaped->status, reaped->error_count,
                                        reaped->number_of_packets, nonZeroPkts, errPkts,
                                        firstNonZeroIdx, firstNonZeroLen);
                }
                for (int p = 0; p < reaped->number_of_packets; ++p) {
                    const auto& pkt = reaped->iso_frame_desc[p];
                    if (pkt.status == 0 && pkt.actual_length > 0) {
                        const uint8_t* pktData =
                            base + static_cast<size_t>(p) * static_cast<size_t>(config_.maxPacketSize);
                        decodePacket(pktData, pkt.actual_length);
                        packetsOk_.fetch_add(1, std::memory_order_relaxed);
                    } else if (pkt.status != 0) {
                        packetsError_.fetch_add(1, std::memory_order_relaxed);
                    }
                    reaped->iso_frame_desc[p].actual_length = 0;
                    reaped->iso_frame_desc[p].status = 0;
                }
                reaped->actual_length = 0;
                reaped->error_count = 0;

                if (running_.load(std::memory_order_acquire)) {
                    if (ioctl(config_.fd, USBDEVFS_SUBMITURB, reaped) < 0) {
                        const int err = errno;
                        lastErrno_.store(err, std::memory_order_release);
                        __android_log_print(ANDROID_LOG_ERROR, kLogTag,
                                            "resubmit USBDEVFS_SUBMITURB failed: errno=%d (%s)",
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

    for (int i = 0; i < kNumUrbs; ++i) {
        auto* urb = reinterpret_cast<usbdevfs_urb*>(urbStorage_[i].data());
        ioctl(config_.fd, USBDEVFS_DISCARDURB, urb);
    }
    usbdevfs_urb* reaped = nullptr;
    while (ioctl(config_.fd, USBDEVFS_REAPURBNDELAY, &reaped) == 0) {
    }
}

void UsbfsIsoCapture::decodePacket(const uint8_t* data, uint32_t actualLength) noexcept {
    const int channels = config_.channels;
    const int subslot = config_.subslotSize;
    const int frameBytes = channels * subslot;
    if (frameBytes <= 0) {
        return;
    }

    const uint32_t maxBytes = std::min(actualLength, static_cast<uint32_t>(config_.maxPacketSize));
    const int numFrames = static_cast<int>(maxBytes) / frameBytes;
    if (numFrames <= 0) {
        return;
    }

    float maxL = 0.0f;
    float maxR = 0.0f;
    const uint8_t* ptr = data;

    for (int i = 0; i < numFrames; ++i) {
        float sampleL = 0.0f;
        float sampleR = 0.0f;

        if (subslot == 3) {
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
        } else if (subslot == 4) {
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

        capL_[i] = sampleL;
        capR_[i] = sampleR;
        maxL = std::max(maxL, std::fabs(sampleL));
        maxR = std::max(maxR, std::fabs(sampleR));
    }

    sink_->push(capL_.data(), capR_.data(), static_cast<size_t>(numFrames));
    framesCaptured_.fetch_add(static_cast<uint64_t>(numFrames), std::memory_order_relaxed);
    peakL_.store(maxL, std::memory_order_relaxed);
    peakR_.store(maxR, std::memory_order_relaxed);
}

} // namespace tusb_looper
