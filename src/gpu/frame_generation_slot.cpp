#include "frame_generation.h"
#include "device.h"
#include "thread_load.h"
#include "texture_bytes.h"

#include <rex/logging/log_category.h>

namespace mcla::gpu {

bool FrameGeneration::EnsureGenerationImages(uint32_t width, uint32_t height,
                                             uint32_t output_width, uint32_t output_height,
                                             plume::RenderFormat format,
                                             plume::RenderTextureFlags output_flags) {
  const bool ready = passes_->EnsureImage(color_, width, height, format, "frame generation scene") &&
      passes_->EnsureImage(generated_, width, height, format, "frame generation output", output_flags) &&
      passes_->EnsureImage(composed_, width, height, format, "frame generation composed");
  return output_fallback::PresentImagesAvailable(ready, output_width, output_height,
      [this](uint32_t w, uint32_t h, output_fallback::Kind kind) {
        device_->RecordLargeOutputFailure(w, h, kind);
      });
}
using Clock = std::chrono::steady_clock;

bool FrameGeneration::AcquireSlot(uint32_t width, uint32_t height, plume::RenderFormat format,
                                  uint32_t output_width, uint32_t output_height, Pair* out) {
  const uint32_t index = slot_cursor_;
  {
    std::unique_lock lock(mu_);
    if (!device_ || device_->IsLost() || PresentationBlocked()) return false;
    if (!slot_free_[index]) {
      if (stalled_) {
        ++stats_.dropped;
        return false;
      }
      const auto begin = Clock::now();
      ++stats_.slot_waits;
      const ScopedGpuWait gpu_wait;  // the render thread waits for the pacer, which waits for the GPU
      cv_.wait_for(lock, kStallTimeout, [&] {
        return slot_free_[index] || stop_ || device_->IsLost() || PresentationBlocked();
      });
      const auto waited = Clock::now() - begin;
      stats_.slot_wait_ms += std::chrono::duration<double, std::milli>(waited).count();
      // The pacer's own doing: left out of the rendered interval it paces from (Process).
      pending_slot_wait_us_ +=
          std::chrono::duration_cast<std::chrono::microseconds>(waited).count();
      if (device_->IsLost()) return false;
      if (!slot_free_[index] || PresentationBlocked()) {
        stalled_ = true;
        ++stats_.dropped;
#ifdef _WIN32
        REXLOG_WARN("[gpu] frame generation: the pacer took no pair for {} ms; it is called stalled "
                    "and frames are dropped until it takes one (a present or an acquire is stuck "
                    "in the driver, or the window is hidden)",
                    kStallTimeout.count());
#else
        PacerTimedOut("free present slot");
#endif
        return false;
      }
    }
    slot_free_[index] = false;
  }
  Slot& slot = slots_[index];
  const bool images_ready =
      passes_->EnsureImage(slot.generated, width, height, format, "frame generation present image") &&
      passes_->EnsureImage(slot.real, width, height, format, "frame generation present image");
  if (!output_fallback::PresentImagesAvailable(images_ready, output_width, output_height,
      [this](uint32_t w, uint32_t h, output_fallback::Kind kind) {
        device_->RecordLargeOutputFailure(w, h, kind);
      })) {
    {
      std::lock_guard lock(mu_);
      slot_free_[index] = true;
    }
    if (width != 0 && height != 0) {
      // Most likely the card is full (Device::CreateTexture said so): off until there is room again,
      // not frames dropped for as long as it lasts.
      ImagesFailed("present", 2 * TextureBytes(width, height, 1, format));
    }
    return false;
  }
  out->index = index;
  out->generated = &slot.generated;
  out->real = &slot.real;
  return true;
}

}  // namespace mcla::gpu
