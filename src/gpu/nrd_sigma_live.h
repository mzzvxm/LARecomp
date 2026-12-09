#pragma once

#include "denoiser_bounce_guides.h"
#include "frame.h"
#include "nrd_sigma_api.h"

namespace mcla::gpu {

class CitySunSigma {
 public:
  CitySunSigma(Device& device, FrameRing& frames, HostPasses& passes);
  ~CitySunSigma();
  bool available() const { return bool(api_); }
  bool Prepare(uint32_t width, uint32_t height);
  HostImage& distance() { return distance_; }
  HostImage& resolved() { return resolved_; }
  const HostImage* Record(plume::RenderCommandList& list, const HostImage& depth, const HostImage& legacy,
                          const denoiser_capture::GuideView& camera, const float (&sun)[3], float tangent,
                          uint64_t frame, bool reset);
  void FinishRecording();
  void Release();

 private:
  struct Api;
  struct State;
  void Convert(plume::RenderCommandList& list, plume::RenderDescriptorSet& set, bool resolve,
               const HostImage& signal, const HostImage& legacy, HostImage& output, float tangent);

  Device& device_;
  FrameRing& frames_;
  HostPasses& passes_;
  std::shared_ptr<const Api> api_;
  std::unique_ptr<State> state_;
  std::shared_ptr<void> recording_;
  FrameWork work_;
  HostImage distance_, resolved_, penumbra_, encoded_;
  denoiser_capture::GuideView previous_;
  std::array<float, 3> previous_sun_{};
  float previous_tangent_ = 0.0f;
  uint64_t previous_frame_ = 0;
  bool submitted_ = false;
};

}  // namespace mcla::gpu
