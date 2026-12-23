#pragma once
// The clouds' decisions that need no device (clouds_rules_test.cpp).

#include <algorithm>
#include <cstddef>
#include <cstdint>

#include "clouds_settings.h"
#include "menu_world.h"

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

// The game draws the environment map as two hemispheres into one surface, the left one and then the right one, and
// copies the whole surface after each (side_view_env.cpp). The sky goes over one half at each copy, the one just drawn:
// over the whole surface at the first copy, the right hemisphere's own draws cover it again, and the two halves of
// every reflection show different skies.
struct Columns {
  uint32_t begin = 0;
  uint32_t end = 0;
};
inline Columns EnvColumns(uint32_t copy, uint32_t width) {
  if (copy == 0) return {0, width / 2};
  if (copy == 1) return {width / 2, width};
  return {};
}

// The views that get volumetric clouds and the physically based sky: the city, in play and behind the pause menu. The
// garage is indoors, and the map looks straight down, where clouds would cover it.
inline bool TakesClouds(menu_world::World world) {
  return world != menu_world::World::kGarage && world != menu_world::World::kMap;
}

// The game's own 2D clouds are thinned only where volumetric clouds go over the same sky. A mirror has none, nor has a view
// that takes none; the environment map's sky has them when the panorama is composited onto it.
inline bool ThinGameClouds(bool mirror, bool main_view_shader, bool main_view_has_clouds, bool env_map_has_clouds) {
  return !mirror && (main_view_shader ? main_view_has_clouds : env_map_has_clouds);
}

}  // namespace mcla::gpu::clouds
