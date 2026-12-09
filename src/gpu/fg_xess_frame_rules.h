#pragma once

#include <array>
#include <cstdint>

#include "temporal_math.h"

namespace mcla::gpu {

struct XessExtent {
  uint32_t width = 0;
  uint32_t height = 0;
  bool operator==(const XessExtent&) const = default;
};

constexpr bool XessMotionMatches(uint64_t frame, uint64_t motion_frame, XessExtent render,
                                 XessExtent depth, XessExtent motion) {
  return frame == motion_frame && render.width && render.height && depth == render && motion == render;
}

struct XessGeometry {
  XessExtent render;
  XessExtent output;
  std::array<uint32_t, 4> region{};
  bool operator==(const XessGeometry&) const = default;
};

struct XessInputHistory {
  uint64_t frame = 0;
  XessGeometry geometry;
  constexpr bool ResetFor(uint64_t next, const XessGeometry& next_geometry, bool cut) const {
    return cut || !frame || next - 1 != frame || geometry != next_geometry;
  }
};

inline std::array<float, 16> XessRowMajor(const temporal::Mat4& matrix) {
  std::array<float, 16> result{};
  for (int row = 0; row < 4; ++row) {
    for (int column = 0; column < 4; ++column) {
      result[row * 4 + column] = static_cast<float>(matrix.m[row][column]);
    }
  }
  return result;
}

}  // namespace mcla::gpu
