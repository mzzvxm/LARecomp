#pragma once

#include <cstdint>

namespace mcla::gpu {

inline constexpr uint32_t kBindlessTextureCount = 32768;

inline constexpr uint32_t kNullTexture2DSlot = 0;
inline constexpr uint32_t kNullTexture3DSlot = 1;
inline constexpr uint32_t kNullTextureCubeSlot = 2;
inline constexpr uint32_t kNullUintTexture2DSlot = 3;
inline constexpr uint32_t kNullTextureMSSlot = 4;
inline constexpr uint32_t kNullUintTextureMSSlot = 5;
inline constexpr uint32_t kFirstAllocatableTextureSlot = kNullUintTextureMSSlot + 1;

}  // namespace mcla::gpu
