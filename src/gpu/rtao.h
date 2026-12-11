#pragma once

#include <array>
#include <deque>
#include <memory>
#include <optional>
#include <string>

#include "ao.h"
#include "city_rt_shadow_rules.h"
#include "denoiser_router.h"
#include "frame.h"
#include "gi_pixel_rules.h"
#include "host_passes.h"
#include "rtao_rules.h"
#include "rtao_setting.h"

namespace mcla::gpu {

class CarRtScene;
class CityRtScene;
class RtSceneService;
class RtAoDenoise;
class RtAoCompose;
class NrdOcclusionPass;
struct CarRtView;

class RtAo {
 public:
  static constexpr uint32_t kNoSlot = 0xFFFFFFFFu;
  RtAo();
  ~RtAo();
  RtAo(const RtAo&) = delete;
  RtAo& operator=(const RtAo&) = delete;

  void Initialize(Device&, FrameRing&, BindlessHeap&, HostPasses&, PassTiming&, CarRtScene&, CityRtScene*, RtSceneService&, bool listed_at_start);
  void Shutdown();
  bool available() const;
  void BeginFrame(const rtao_setting::Decision&, bool view_supported);
  bool wanted() const { return wanted_; }
  void SetRawMode(bool raw) { raw_ = raw; }
  bool WantsNrd();
  void TrackRoute(denoiser::Outcome outcome, const char* shown = nullptr);
  bool raw_frame() const { return plan_.raw; }

  struct Inputs {
    const HostImage* depth = nullptr;
    uint32_t normal_slot = kNoSlot;
    uint32_t stencil_slot = kNoSlot;
    uint32_t stencil_sample = 0;
    bool stencil_ms = false;
    uint32_t render[2] = {};
    float tan_x = 0, tan_y = 0, fade_end = 160.0f;
    float look_radius = 3.0f, look_power = 3.6f, look_floor = 0.1f, car_reach = 0.4f;
    uint64_t noise_index = 0;
    uint32_t noise_code = 0;
    uint64_t frame = 0;
    uint32_t history_slot = kNoSlot;
    uint32_t motion_slot = kNoSlot;
    bool interior = false;
    bool cockpit = false;
    bool paired_distance = false;
  };

  rtao::Plan PlanFrame(const Inputs&, const CarRtView& top_level, bool bounce_light_on);
  bool RecordTrace(plume::RenderCommandList*, const Inputs&);
  // R32F metres from the receiver, -1 for a miss and -2 for an invalid sample.
  const HostImage* DistanceImage() const { return recorded_ && distance_.texture ? &distance_ : nullptr; }
  struct FilterInputs {
    bool ours = true;
    AmbientOcclusion::FrameCameraOut camera;
    AmbientOcclusion::VehicleTableOut vehicles;
    bool cut = false;
    bool nrd = false;
    const temporal::Camera* nrd_camera = nullptr;
    const HostImage* vehicle_table = nullptr;
    float jitter[2] = {};
  };
  bool RecordFilter(plume::RenderCommandList*, const FilterInputs&);
  struct ComposeInputs {
    uint32_t plan_ao[2] = {};
    uint32_t screen_term_slot = kNoSlot;
    uint32_t bounce_slot = kNoSlot;
    float power = 3.6f, floor = 0.1f;
    int view = 0;
    // The car pass's occlusion image (r = open share), only in the mcla_gpu_rtao_blend_car A/B frame: the compose takes the darker of it and the trace on a vehicle's pixels.
    uint32_t car_term_slot = kNoSlot;
  };
  uint32_t RecordCompose(plume::RenderCommandList*, const ComposeInputs&);
  const HostImage* ComposedImage(uint32_t slot) const;
  void OnPresent();
  uint64_t HeldBytes() const;
  std::string CensusText() const;

 private:
  void FinishRoutes();
  struct RouteWork {
    FrameWork work;
    denoiser::Plan plan;
    denoiser::Outcome outcome;
    uint64_t frame;
    const char* shown;
  };
  denoiser::Plan route_plan_;
  std::deque<RouteWork> route_work_;
  std::optional<denoiser::Result> last_route_;
  friend class AmbientOcclusion;
  bool PipelineReady(bool ms);
  bool EnsureImages(uint32_t width, uint32_t height, bool paired_distance);
  void ReleaseImages();
  bool EnsureSharedHistory();
  void ReleaseSharedHistory();
  bool MatchCabinGuide(const Inputs&) const;
  std::array<uint32_t, 5> SharedConfiguration(const Inputs&) const;
  void CloseSpan(plume::RenderCommandList*);
  void ReadStats(uint64_t frame, uint64_t mesh_epoch, bool probe);
  void NoteFallback(uint64_t frame, rtao::Fallback);

  Device* device_ = nullptr;
  FrameRing* frames_ = nullptr;
  BindlessHeap* heap_ = nullptr;
  HostPasses* passes_ = nullptr;
  PassTiming* timing_ = nullptr;
  CityRtScene* city_ = nullptr;
  RtSceneService* service_ = nullptr;
  const CarRtView* top_level_ = nullptr;
  std::unique_ptr<RtAoDenoise> denoise_;
  std::unique_ptr<RtAoCompose> compose_;
  std::unique_ptr<NrdOcclusionPass> nrd_;
  rtao::NrdStartGate nrd_start_;
  plume::RenderDescriptorSetBuilder output_builder_;
  std::unique_ptr<plume::RenderPipelineLayout> layout_;
  std::unique_ptr<plume::RenderShader> shader_[2];
  std::unique_ptr<plume::RenderPipeline> pipeline_[2];
  std::unique_ptr<plume::RenderDescriptorSet> output_[2];
  std::unique_ptr<plume::RenderBuffer> stats_, zeros_, readback_;

  HostImage signal_, depth_[2], normal_, id_share_, distance_;
  const HostImage* filtered_ = nullptr;
  const HostImage* depth_full_ = nullptr;
  uint32_t normal_slot_ = kNoSlot, parity_ = 0;
  // The trace's stencil plane, kept for the compose (it reads the vehicle IDs of the full size picture with it).
  uint32_t stencil_slot_ = kNoSlot, stencil_sample_ = 0, render_[2] = {};
  bool stencil_ms_ = false;
  uint32_t previous_size_[2] = {};
  float tan_[2] = {}, previous_tan_[2] = {};
  HostImage shared_history_[2];
  uint32_t shared_history_index_ = 0;
  bool shared_ = false, shared_history_valid_ = false;
  bool alpha_auto_ = false, want_shared_ = false;
  uint64_t frame_ = 0, previous_frame_ = 0, shared_history_frame_ = 0;
  uint64_t shared_mesh_epoch_ = 0;
  float shared_range_ = 0.0f;
  uint32_t shared_cap_ = 0;
  bool shared_cabin_screen_ = false;
  std::array<uint32_t, 5> shared_configuration_{};
  bool previous_ours_ = false, recorded_ = false;
  bool match_cabin_guide_ = false, previous_match_cabin_guide_ = false;
  bool listed_ = false, failed_[2] = {};
  bool wanted_ = false, selected_ = false, view_supported_ = false, raw_ = false;
  bool blend_car_ = false, cabin_screen_ = false, interior_ = false, cabin_closed_ = false;
  bool readback_busy_ = false, probe_due_ = false;
  uint64_t player_mesh_key_ = 0, mesh_epoch_ = 0, last_probe_ = 0;
  rtao::Screen screen_ = rtao::Screen::kAuto;
  rtao::Interior interior_policy_ = rtao::Interior::kAuto;
  rtao::Budget budget_ = {};
  rtao::Plan plan_;
  city_rt_shadow::AlphaMode alpha_ = city_rt_shadow::AlphaMode::kStochastic;
  float reach_override_ = 0, range_override_ = 0;
  uint32_t rays_ = 0, scale_ = 0, check_ = 0;
  int view_ = 0;
  uint64_t passes_run_ = 0, closed_probes_ = 0, open_probes_ = 0, idle_ = 0;
  uint64_t next_sample_ = 0;
  std::array<uint64_t, 7> fallback_{};
  std::array<uint64_t, 7> counters_{};
  std::array<uint32_t, 6> last_state_{};
};

}  // namespace mcla::gpu
