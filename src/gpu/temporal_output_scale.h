#pragma once

#include "output_guard.h"
#include "render_scale.h"

namespace mcla::gpu {

// Probes and prewarming must use a size the active backend can actually run.
inline Scale UpscalerOutputForBackend(const RenderScaleChoice& window, Scale fallback, bool metal) {
  const Scale output = window.window_width && window.window_height
      ? ChooseUpscalerOutputScale(window.asked, window.fsr, window.preset,
                                  window.window_width, window.window_height).scale
      : fallback;
  return output_guard::BackendCeiling(output, metal);
}

}  // namespace mcla::gpu
