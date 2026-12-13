#pragma once

#include <cstdint>
#include <string>

namespace looper_core::WavExporter {

// Non-RT 24-bit signed PCM stereo WAV exporter.
// Mixes layers [0..layerCount - 1], applies gain, clamps to [-1.0f, 1.0f],
// and writes little-endian 24-bit PCM frames to filePath.
bool exportMixdown(const std::string& filePath,
                   const float* const* layerL,
                   const float* const* layerR,
                   uint8_t layerCount,
                   uint32_t numSamples,
                   uint32_t sampleRate,
                   float gain = 1.0f,
                   std::string* errorOut = nullptr);

} // namespace looper_core::WavExporter
