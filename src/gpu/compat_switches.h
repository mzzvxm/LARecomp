#pragma once
// Hidden switches for comparing on a graphics card that draws textures or foliage wrongly (set in
// larecomp.toml, read at start). Each is off by default. The rules are here so that they can be
// checked without the game.

#include <bit>
#include <cstdint>
#include <string>
#include <string_view>

#include "format.h"

namespace mcla::gpu::compat {

// Which block formats are decompressed to RGBA8 on the processor although the card could take them.
enum class CpuDecompress : uint8_t { kOff, kDxt3, kDxt5, kAll };

inline CpuDecompress ParseCpuDecompress(std::string_view text) {
  if (text == "dxt3") return CpuDecompress::kDxt3;
  if (text == "dxt5") return CpuDecompress::kDxt5;
  if (text == "all") return CpuDecompress::kAll;
  return CpuDecompress::kOff;
}

constexpr bool Decompresses(CpuDecompress mode, format::TextureDecompress kind) {
  switch (mode) {
    case CpuDecompress::kDxt3: return kind == format::TextureDecompress::kDXT2_3;
    case CpuDecompress::kDxt5: return kind == format::TextureDecompress::kDXT4_5;
    case CpuDecompress::kAll: return kind != format::TextureDecompress::kNone;
    case CpuDecompress::kOff: break;
  }
  return false;
}

// The smallest magnitude an alpha test's threshold takes when "greater than zero" becomes the
// ">=" the shaders run: the smallest normal float, or 2^-13 for a card that may flush or round it.
inline constexpr float kAlphaFloorDefault = 1.17549435e-38f;
inline constexpr float kAlphaFloorCoarse = 0x1p-13f;

// Written once at start, before the render thread reads it.
inline float g_alpha_floor = kAlphaFloorDefault;

// The next float above `v` (away from zero for a negative one), never closer to zero than `floor`.
inline float NextAbove(float v, float floor) {
  uint32_t bits = std::bit_cast<uint32_t>(v);
  bits = v >= 0.0f ? bits + 1 : bits - 1;
  float out = std::bit_cast<float>(bits);
  if (out > 0.0f && out < floor) {
    out = floor;
  } else if (out < 0.0f && out > -floor) {
    out = -floor;
  }
  return out;
}

// Whether a texture just created is discarded before its first use: D3D12 asks for that (or a
// clear, or a copy) of a render or depth target placed in a heap that was used before.
constexpr bool DiscardsAtCreation(bool enabled, bool d3d12, bool render_or_depth_target) {
  return enabled && d3d12 && render_or_depth_target;
}

// The one line for the log; empty when every switch is at its default.
inline std::string Describe(CpuDecompress mode, bool coarse_alpha_floor, bool discard_targets) {
  std::string line;
  const auto add = [&line](std::string_view text) {
    if (!line.empty()) line += ", ";
    line += text;
  };
  if (mode == CpuDecompress::kDxt3) add("mcla_gpu_cpu_decompress = dxt3");
  if (mode == CpuDecompress::kDxt5) add("mcla_gpu_cpu_decompress = dxt5");
  if (mode == CpuDecompress::kAll) add("mcla_gpu_cpu_decompress = all");
  if (coarse_alpha_floor) add("mcla_gpu_alpha_floor_coarse = true");
  if (discard_targets) add("mcla_gpu_discard_new_targets = true");
  return line;
}

}  // namespace mcla::gpu::compat
