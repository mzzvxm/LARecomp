#pragma once

#include <string_view>

#include "temporal_backend.h"
#include "upscale_modes.h"

namespace mcla::gpu {

inline std::string_view MetalFxUnavailableReason(const BackendStatus& status) {
  return status.reason.empty() ? std::string_view("reason unavailable") : std::string_view(status.reason);
}

// MetalFX reports RenderTarget in outputTextureUsage, in addition to shader writes.
inline constexpr plume::RenderTextureFlags OutputFlagsFor(Upscaler upscaler) {
  auto flags = plume::RenderTextureFlag::STORAGE | plume::RenderTextureFlag::UNORDERED_ACCESS;
  if (upscaler == Upscaler::kMetalFx) flags |= plume::RenderTextureFlag::RENDER_TARGET;
  return flags;
}

inline bool MetalFxOutputChanges(uint32_t old_width, uint32_t old_height,
                                 plume::RenderTextureFlags old_flags, uint32_t width, uint32_t height,
                                 plume::RenderTextureFlags flags) {
  return old_width != width || old_height != height || old_flags != flags;
}

inline uint32_t MetalFxModeMask(float minimum, float maximum) {
  uint32_t mask = 0;
  for (uint32_t i = 0; i < kFsrModeCount; ++i) {
    const double ratio = upscale_modes::kFsrModes[i].ratio;
    if (ratio >= minimum && ratio <= maximum) mask |= 1u << i;
  }
  return mask;
}

inline const char* MetalFxProbeRefusal(bool device, bool supported, float minimum, float maximum) {
  if (!device) return "the Metal device is unavailable";
  if (!supported) return "the Metal device does not support temporal scaling";
  if (!MetalFxModeMask(minimum, maximum)) return "the device supports none of the available scaling modes";
  return nullptr;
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
