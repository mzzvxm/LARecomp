#pragma once
// Embedded RealityFX volumetric cloud noise textures (zstd-compressed).
// Three 2D textures and three 64x64x64 Worley volumes, bound as 3D textures.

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
