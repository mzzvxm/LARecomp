#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace mcla::gpu::nrd_sun {

// A 360-frame native-4K drive at the default sun size measured a maximum
// projected radius of 84.59278 pixels on the 1920x1080 trace grid. Round up
// and add 25% headroom for the coarse-grid design.
constexpr double kDriveRadiusPixels = 84.6;
constexpr double kDriveRadiusHeadroom = 1.25;

struct GridChoice {
  uint32_t width = 0;
  uint32_t height = 0;
  bool fits = false;
};

// The footprint and kernel are measured in pixels of the fine trace grid.
// fits tells the caller whether even the smallest grid can contain the
// supplied bound; an unrepresentable bound still returns that grid.
inline GridChoice ChooseGrid(uint32_t width, uint32_t height, double footprint,
                             double headroom, double kernel) {
  if (!width || !height || !std::isfinite(footprint) || footprint < 0.0 ||
      !std::isfinite(headroom) || headroom < 1.0 || !std::isfinite(kernel) || kernel <= 0.0) return {};
  const double bound = footprint * headroom;
  const double scale = bound == 0.0 ? 1.0 : std::min(1.0, kernel / bound);
  const auto scaled = [scale](uint32_t size) {
    return std::max(1u, static_cast<uint32_t>(std::floor(double(size) * scale)));
  };
  const GridChoice grid{scaled(width), scaled(height), false};
  return {grid.width, grid.height, bound * double(grid.height) / height <= kernel};
}

}  // namespace mcla::gpu::nrd_sun
