#pragma once

#include "denoiser_take.h"
#include "host_passes.h"

namespace mcla::gpu::denoiser_capture {

GuideView MakeBounceGuideView(Camera source, const float position[3], Rect render,
                              Rect grid, uint32_t step);

class BounceGuidePass {
 public:
  enum class Mode { kCapture, kBounce, kCitySun };
  explicit BounceGuidePass(Device& device, Mode mode = Mode::kCapture) : device_(device), mode_(mode) {}
  bool Record(plume::RenderCommandList& list, FrameRing& frames, const GuideFrame& view,
              const HostImage& depth, const HostImage& normal);
  // Only pixels with a finite, positive native bounce view depth have valid filtered output.
  static const std::array<PlaneType, 3>& PlaneTypes();
  const std::array<HostImage, 3>& images() const { return images_; }

 private:
  bool EnsurePipeline();
  bool EnsureImages(FrameRing& frames, Rect grid);

  Device& device_;
  Mode mode_;
  plume::RenderDescriptorSetBuilder bindings_;
  std::array<uint32_t, 5> slots_{};
  std::unique_ptr<plume::RenderPipelineLayout> layout_;
  std::unique_ptr<plume::RenderPipeline> pipeline_;
  std::array<HostImage, 3> images_;
};

}  // namespace mcla::gpu::denoiser_capture
