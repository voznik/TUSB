#include "looper_core/WavExporter.h"

#include <algorithm>
#include <cmath>
#include <vector>

#define DR_WAV_IMPLEMENTATION
#include "dr_wav.h"

namespace looper_core::WavExporter {

namespace {

constexpr uint32_t kChunkFrames = 4096;

void setError(std::string* errorOut, const std::string& message) {
    if (errorOut != nullptr) {
        *errorOut = message;
    }
}

} // namespace

bool exportMixdown(const std::string& filePath,
                   const float* const* layerL,
                   const float* const* layerR,
                   uint8_t layerCount,
                   uint32_t numSamples,
                   uint32_t sampleRate,
                   float gain,
                   std::string* errorOut) {
    if (filePath.empty()) {
        setError(errorOut, "Output file path must not be empty");
        return false;
    }
    if (numSamples == 0) {
        setError(errorOut, "numSamples must be greater than 0");
        return false;
    }
    if (sampleRate == 0) {
        setError(errorOut, "sampleRate must be greater than 0");
        return false;
    }
    if (layerCount == 0) {
        setError(errorOut, "layerCount must be greater than 0");
        return false;
    }
    if (layerL == nullptr || layerR == nullptr) {
        setError(errorOut, "Layer pointer arrays must not be null");
        return false;
    }
    for (uint8_t i = 0; i < layerCount; ++i) {
        if (layerL[i] == nullptr || layerR[i] == nullptr) {
            setError(errorOut, "Layer channel pointer must not be null");
            return false;
        }
    }
    if (!std::isfinite(gain)) {
        setError(errorOut, "gain must be finite");
        return false;
    }

    drwav_data_format format{};
    format.container = drwav_container_riff;
    format.format = DR_WAVE_FORMAT_PCM;
    format.channels = 2;
    format.sampleRate = sampleRate;
    format.bitsPerSample = 24;

    drwav wav{};
    if (!drwav_init_file_write(&wav, filePath.c_str(), &format, nullptr)) {
        setError(errorOut, "Failed to open WAV file for writing: " + filePath);
        return false;
    }

    const uint32_t initialChunk = std::min(numSamples, kChunkFrames);
    std::vector<float> mixInterleaved(static_cast<size_t>(initialChunk) * 2u);
    std::vector<drwav_int32> s32Interleaved(static_cast<size_t>(initialChunk) * 2u);
    // drwav_write_pcm_frames writes raw packed bytes: 3 bytes per 24-bit sample.
    std::vector<drwav_uint8> s24Interleaved(static_cast<size_t>(initialChunk) * 2u * 3u);

    uint32_t offset = 0;
    while (offset < numSamples) {
        const uint32_t chunk = std::min(numSamples - offset, kChunkFrames);
        const size_t sampleCount = static_cast<size_t>(chunk) * 2u;

        for (uint32_t i = 0; i < chunk; ++i) {
            const uint32_t frameIdx = offset + i;
            float sumL = 0.0f;
            float sumR = 0.0f;
            for (uint8_t layer = 0; layer < layerCount; ++layer) {
                sumL += layerL[layer][frameIdx];
                sumR += layerR[layer][frameIdx];
            }

            sumL *= gain;
            sumR *= gain;

            const float clampedL = std::isnan(sumL) ? 0.0f : std::clamp(sumL, -1.0f, 1.0f);
            const float clampedR = std::isnan(sumR) ? 0.0f : std::clamp(sumR, -1.0f, 1.0f);
            mixInterleaved[static_cast<size_t>(i) * 2u] = clampedL;
            mixInterleaved[static_cast<size_t>(i) * 2u + 1u] = clampedR;
        }

        drwav_f32_to_s32(s32Interleaved.data(), mixInterleaved.data(), sampleCount);

        for (size_t s = 0; s < sampleCount; ++s) {
            const uint32_t u = static_cast<uint32_t>(s32Interleaved[s]);
            const size_t byteIdx = s * 3u;
            s24Interleaved[byteIdx + 0u] = static_cast<drwav_uint8>((u >> 8) & 0xFFu);
            s24Interleaved[byteIdx + 1u] = static_cast<drwav_uint8>((u >> 16) & 0xFFu);
            s24Interleaved[byteIdx + 2u] = static_cast<drwav_uint8>((u >> 24) & 0xFFu);
        }

        const drwav_uint64 framesWritten =
            drwav_write_pcm_frames(&wav, chunk, s24Interleaved.data());
        if (framesWritten != chunk) {
            drwav_uninit(&wav);
            setError(errorOut, "Failed while writing PCM frames to WAV file");
            return false;
        }

        offset += chunk;
    }

    if (drwav_uninit(&wav) != DRWAV_SUCCESS) {
        setError(errorOut, "Failed to finalize WAV file");
        return false;
    }

    return true;
}

} // namespace looper_core::WavExporter
