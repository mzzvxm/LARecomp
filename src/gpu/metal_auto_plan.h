#pragma once

#include "metal_auto_model.h"
#include "upscale_sizes.h"

namespace mcla::gpu::metal_auto {

// An unavailable automatic scaler gives the frame limit back to the player.
// Invalidate the cached choice so a later recovery republishes it.
template <typename Publish>
inline void ResetIfFallback(Upscaler path, std::array<uint32_t, 6>& key,
                            bool& has_choice, Publish publish) {
  if (path == Upscaler::kMetalFx || !has_choice) return;
  key = {};
  has_choice = false;
  publish(0);
}

// This is the Auto part of the frame-boundary path update. A failed probe or
// missing guest size must release the old limit just like a backend failure.
template <typename Choose, typename Publish>
inline Upscaler UpdatePath(bool waiting_for_resize, bool guest_ready, UpscaleMode& mode,
                           UpscaleMode cached_mode, std::array<uint32_t, 6>& key,
                           bool& has_choice, Choose choose, Publish publish) {
  Upscaler path = Upscaler::kMetalFx;
  if (waiting_for_resize) {
    if (has_choice) mode = cached_mode;
    else path = Upscaler::kOff;
  } else if (!guest_ready || !choose(&mode)) {
    path = Upscaler::kOff;
  }
  ResetIfFallback(path, key, has_choice, publish);
  return path;
}

// Use the same rounded sizes as the actual scaler request. A nominal 3x mode
// can exceed the device's limit when the scene size is rounded down.
inline std::array<Candidate, 5> Candidates(Scale output, UpscaleExtent guest,
                                          double minimum, double maximum, uint32_t mode_mask) {
  std::array<Candidate, 5> result{};
  const UpscaleExtent target = UpscaleSizeAt(output, guest);
  for (uint32_t i = 0; i < result.size(); ++i) {
    const auto sizing = SolveUpscaleSize(output, guest, Upscaler::kMetalFx, UpscaleMode(i));
    result[i] = {i, sizing.render.width, sizing.render.height,
                 (mode_mask & (1u << i)) &&
                     SupportedSize(sizing.render.width, sizing.render.height,
                                   target.width, target.height, minimum, maximum)};
  }
  return result;
}

}  // namespace mcla::gpu::metal_auto
