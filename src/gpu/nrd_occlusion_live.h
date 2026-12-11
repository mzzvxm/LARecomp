#pragma once

#include "denoiser_bounce_guides.h"
#include "frame.h"
#include "nrd_occlusion_api.h"

namespace mcla::gpu {

class NrdOcclusionPass {
 public:
  NrdOcclusionPass(Device&, FrameRing&, HostPasses&);
  ~NrdOcclusionPass();
  bool available() const { return bool(api_); }
  bool Prepare(uint32_t width, uint32_t height, float reach, bool& start_failed);
  const HostImage* Previous(uint32_t width, uint32_t height, float reach) const;
  const HostImage* Record(plume::RenderCommandList&, const HostImage& distance,
      const HostImage& depth, const HostImage& normal,
      const denoiser_capture::BounceGuidePass::WorldAoInputs&,
      const denoiser_capture::GuideView&, uint64_t frame, bool reset);
  void Release();

 private:
  struct Api;
  struct State;
  void FinishRecording();
  Device& device_;
  FrameRing& frames_;
  HostPasses& passes_;
  std::shared_ptr<const Api> api_;
  std::unique_ptr<State> state_;
  std::shared_ptr<void> recording_;
  FrameWork work_;
  HostImage input_, output_;
  denoiser_capture::GuideView previous_;
  uint64_t previous_frame_ = 0;
  float reach_ = 0;
  bool submitted_ = false;
  bool output_valid_ = false;
};
}  // namespace mcla::gpu
