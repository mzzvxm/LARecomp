#pragma once
// Embedded RealityFX volumetric cloud noise textures (zstd-compressed).
// All 3D 64x64x64 Worley volumes are pre-packed as 512x512 2D 8x8 tile atlases
// so they bind as standard 2D textures across D3D12, Vulkan, Metal, and Android.

#include <cstddef>
#include <cstdint>

namespace mcla::gpu::clouds_data {

inline constexpr size_t kNoiseOffset = 0;
inline constexpr size_t kNoiseSize = 512 * 512 * 4;

inline constexpr size_t kCurlOffset = kNoiseOffset + kNoiseSize;
inline constexpr size_t kCurlSize = 32 * 1024 * 4;

inline constexpr size_t kCloudTypesOffset = kCurlOffset + kCurlSize;
inline constexpr size_t kCloudTypesSize = 128 * 128 * 4;

inline constexpr size_t kWorleyBubblyOffset = kCloudTypesOffset + kCloudTypesSize;
inline constexpr size_t kWorleyBubblySize = 512 * 512 * 1;

inline constexpr size_t kWorleySwirleyOffset = kWorleyBubblyOffset + kWorleyBubblySize;
inline constexpr size_t kWorleySwirleySize = 512 * 512 * 1;

inline constexpr size_t kWorleyNoiseOffset = kWorleySwirleyOffset + kWorleySwirleySize;
inline constexpr size_t kWorleyNoiseSize = 512 * 512 * 4;

inline constexpr size_t kUncompressedSize = kWorleyNoiseOffset + kWorleyNoiseSize;

extern const uint8_t kCompressedData[];
extern const size_t kCompressedSize;

}  // namespace mcla::gpu::clouds_data
