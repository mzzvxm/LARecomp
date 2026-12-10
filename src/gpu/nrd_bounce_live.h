#pragma once

#include <memory>

#include "denoiser_bounce_guides.h"
#include "denoiser_history.h"
#include "denoiser_router.h"
#include "gi_apply_rules.h"
#include "nrd_bounce_api.h"

namespace mcla::gpu {

bool SupportsNrdPackedGuide(plume::RenderDevice& device);

class BounceNrdPass {
 public:
  BounceNrdPass(Device& device, FrameRing& frames, BindlessHeap& heap, HostPasses& passes);
  ~BounceNrdPass();
  bool available() const { return bool(api_); }

  struct Frame {
    denoiser_capture::GuideView view;
    const gi_apply::Frame& receiver;
    const HostImage& signal;
    const HostImage& direction;
    const HostImage& hit;
    const HostImage& depth;
    const HostImage& normal;
    uint32_t render_width, render_height;
    uint32_t depth_slot, normal_slot, albedo_slot, ao_slot;
    uint32_t stride, sample0;
    bool multisampled;
    uint64_t id;
    denoiser_history::Cause reset;
  };
  const HostImage* Record(plume::RenderCommandList& list, const Frame& frame,
                          denoiser::StartAttempt* start = nullptr);
  void Release();
  void FinishRecording();

 private:
  struct Api;
  struct State;
  struct Recording;
  bool Prepare(uint32_t width, uint32_t height);
  void Dispatch(plume::RenderCommandList& list, const Frame& frame, bool resolve,
                std::unique_ptr<plume::RenderDescriptorSet> set);

  Device& device_;
  FrameRing& frames_;
  BindlessHeap& heap_;
  HostPasses& passes_;
  std::shared_ptr<const Api> api_;
  std::unique_ptr<State> state_;
  std::shared_ptr<Recording> recording_;
  HostImage resolved_;
  denoiser_history::Stream stream_{{0, 0}};
  denoiser_capture::GuideView previous_;
};

}  // namespace mcla::gpu
