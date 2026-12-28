#pragma once

#include "ao_gbuffer.h"
#include "menu_world.h"

namespace mcla::gpu::shafts_sun {

// Only the fallback depends on continuity. A zoom or a cut can change
// both the pose and the lens while the depth still has a valid camera.
inline const temporal::Camera* CameraForDepth(const ao_gbuffer::TriggerCameras& draws,
                                              uint64_t frame, uint32_t samples, bool pause,
                                              const temporal::Camera* previous, bool previous_pause,
                                              bool have_step, double step) {
  if (const auto* camera = draws.Find(frame, samples)) return camera;
  if (!previous || previous->frame + 1 != frame || previous_pause != pause ||
      (pause && !menu_world::LensSteady(have_step, step))) {
    return nullptr;
  }
  return previous;
}

}  // namespace mcla::gpu::shafts_sun
