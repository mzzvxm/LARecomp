#pragma once

#include <optional>

#include "denoiser_bounce_guides.h"
#include "denoiser_router.h"
#include "frame.h"
#include "nrd_sigma_api.h"

namespace mcla::gpu {

class NrdSigmaPass {
 public:
  enum class Mode { kSun, kLocal, kLocalHistoryFree };
  struct LocalShadow {
    const HostImage& hit;
    const HostImage& normal;
    uint32_t channel;
    HostImage* output = nullptr;
    bool* restarted = nullptr;
  };
  NrdSigmaPass(Device& device, FrameRing& frames, HostPasses& passes, Mode mode = Mode::kSun);
  ~NrdSigmaPass();
  bool available() const { return bool(api_); }
  bool Prepare(uint32_t width, uint32_t height, bool* start_failed = nullptr);
  HostImage& distance() { return distance_; }
  HostImage& resolved() { return resolved_; }
  const HostImage* Record(plume::RenderCommandList& list, const HostImage& depth, const HostImage& legacy,
                          const denoiser_capture::GuideView& camera, const float (&sun)[3], float tangent,
                          uint64_t frame, bool reset, const LocalShadow* local = nullptr,
                          denoiser::StartAttempt* start = nullptr);
  std::optional<FrameWorkStatus> FinishRecording();
  void Release();

 private:
  struct Api;
  struct State;
  void ReportDeclined(uint64_t frame) const;
  void ApplyInjectedFault(uint64_t frame);
  void Convert(plume::RenderCommandList& list, plume::RenderDescriptorSet& set, bool resolve,
               const HostImage& signal, const HostImage& legacy, HostImage& output, float tangent,
               const LocalShadow* local, const HostImage& depth);

  Device& device_;
  FrameRing& frames_;
  HostPasses& passes_;
  Mode mode_;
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
