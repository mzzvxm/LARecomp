#pragma once
// The clouds' decisions that need no device (clouds_rules_test.cpp).

#include <algorithm>
#include <cstddef>

#include "clouds_settings.h"

namespace mcla::gpu::clouds {

// The nearest a cloud can be to a camera at height `camera_y`: straight up to the lowest layer of any weather. Scenery
// nearer than this hides every cloud behind it. 0 from inside or above the layers, where nothing may be left out.
template <size_t N>
float NearestCloudDistance(const WeatherPresetSnapshot (&presets)[N], float camera_y) {
  float lowest = presets[0].l0_alt + presets[0].height_offset;
  for (const WeatherPresetSnapshot& p : presets) {
    lowest = std::min(lowest, std::min(p.l0_alt, p.l1_alt) + p.height_offset);
  }
  return std::max(lowest - camera_y, 0.0f);
}

// The panorama has three readers: the reflections, the sun's glare and shafts (both only with the sun above the horizon,
// shafts.cpp) and its own debug view. Without one it is not made.
inline bool WantPanorama(bool clouds_on, bool reflections, float sun_occlusion, float sun_height, bool debug_view) {
  return clouds_on && (reflections || debug_view || (sun_occlusion > 0.01f && sun_height > -0.05f));
}

}  // namespace mcla::gpu::clouds
