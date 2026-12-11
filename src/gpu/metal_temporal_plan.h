#pragma once

#include "temporal_backend.h"
#include "upscale_modes.h"

namespace mcla::gpu {

inline uint32_t MetalFxModeMask(float minimum, float maximum) {
  uint32_t mask = 0;
  for (uint32_t i = 0; i < kFsrModeCount; ++i) {
    const double ratio = upscale_modes::kFsrModes[i].ratio;
    if (ratio >= minimum && ratio <= maximum) mask |= 1u << i;
  }
  return mask;
}

// TemporalInputs already uses MetalFX's previous-minus-current, y-down pixel
// vectors and pixel-space jitter. Exposure, like DLSS's, is automatic.
struct MetalTemporalFrame {
  float motion_x;
  float motion_y;
  float jitter_x;
  float jitter_y;
  bool reset;
};

inline MetalTemporalFrame MetalTemporalFrameFor(const TemporalInputs& inputs, bool dispatched = true) {
  return {inputs.motion_scale[0], inputs.motion_scale[1], inputs.jitter[0], inputs.jitter[1], inputs.reset || !dispatched};
}

}  // namespace mcla::gpu
