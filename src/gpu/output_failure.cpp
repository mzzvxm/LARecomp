#include "device.h"

#include <rex/logging/log_category.h>

namespace mcla::gpu {

void Device::RecordLargeOutputFailure(uint32_t width, uint32_t height, output_fallback::Kind kind) {
  if (width <= 3840 && height <= 2160) return;
  const std::lock_guard lock(output_state_mutex_);
  if (!output_failures_logged_.emplace(width, height).second) return;
  std::error_code error;
  if (output_state_ && output_state_->Remember(width, height, kind, error)) {
    REXLOG_ERROR("[gpu] {} allocation for {}x{} output failed; recorded for a 3840x2160 next-start fallback",
                 output_fallback::Name(kind), width, height);
  } else {
    REXLOG_ERROR("[gpu] {} allocation for {}x{} output failed; could not save the 3840x2160 next-start fallback: {}",
                 output_fallback::Name(kind), width, height, error ? error.message() : "state is unavailable");
  }
}

std::function<void(uint32_t, uint32_t)> Device::MetalScalerFailureRecorder() {
  return [this](uint32_t width, uint32_t height) {
    RecordLargeOutputFailure(width, height, output_fallback::Kind::kUpscaler);
  };
}

}  // namespace mcla::gpu
