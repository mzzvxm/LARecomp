#pragma once

#include "temporal_backend.h"

namespace mcla::gpu {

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
