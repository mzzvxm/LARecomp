#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace mcla::gpu::puddle_mask {

enum class Fallback : size_t { kReplacement, kResolve, kUnsupported, kUnavailable, kCount };
using FallbackCounts = std::array<uint64_t, size_t(Fallback::kCount)>;
inline void CountFallback(FallbackCounts& counts, Fallback reason) { ++counts[size_t(reason)]; }

// A surface is treated as uniformly puddled when at least 60% of the texels
// in the sampled mip range exceed 0.4. An empty or unreadable range is left as-is.
struct Census {
  uint64_t texels = 0;
  uint64_t high = 0;
  bool valid = true;
  bool Selected() const { return valid && texels != 0 && high >= (texels / 5) * 3 + ((texels % 5) * 3 + 4) / 5; }
};

inline bool AddMip(Census& result, std::span<const uint8_t> rgba, uint32_t width, uint32_t height,
                   uint32_t pitch, uint32_t channel, const std::array<float, 256>& values, uint32_t pixel_bytes = 4) {
  if (!result.valid || !width || !height || !pixel_bytes || channel >= pixel_bytes || uint64_t(width) * pixel_bytes > pitch ||
      uint64_t(height - 1) * pitch + uint64_t(width) * pixel_bytes > rgba.size()) {
    result.valid = false;
    return false;
  }
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      result.high += values[rgba[size_t(y) * pitch + size_t(x) * pixel_bytes + channel]] > 0.4f;
      ++result.texels;
    }
  }
  return true;
}

}  // namespace mcla::gpu::puddle_mask
