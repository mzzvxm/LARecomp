#pragma once
// ===========================================================================
// MCLA GPU renderer -- the probe field's per-pixel detail pass: the host
// ===========================================================================
// gi_pixel_rules.h defines ray scheduling, hit and miss shading, denoising, blending, and the raw signal. hlsl/gi_pixel_common.hlsli implements the shader rules;
// hlsl/gi_pixel_trace_cs.hlsl traces the rays. This file defines the Plume compute layout, ray tracing and pass sets, buffers, pipelines,
// the timestamps and the census; and on RtDenoise's first consumer (rt_denoise.h: the DIFFUSE profile over the plain guides).
//
//   WHEN      GiApply::OnTrigger calls Begin / RecordTrace / RecordDenoise / Publish BEFORE its lookup (the lookup reads the image), at the mid-scene depth copy after the occlusion's apply, outside any
//             render pass, in the list the frame's top level was built in. The marks are the apply's ('rt gi pixel' before the trace, 'rt gi denoise' before the temporal stage: gi_apply.cpp): the frame
//             order's table holds them to that file. A frame that does not run the pass records nothing and marks nothing.
//   WHAT      Begin decides (gi_pixel_rules.h Decide: the layout, the field, the top level, the world rows, the hit data, the pipelines, the images), writes the rows (the apply's buffer, the pixel rows)
// and keeps the frame constants. Vehicle lamps come from the world frame. RecordTrace writes the signal and three guides as storage images in one dispatch. RecordDenoise runs RtDenoise's
//             temporal stage (the last frame's result by the camera's motion; this class keeps the last pose, the guides' ping-pong and the history's count) then up to three spatial iterations, and the
//             barriers that let the apply's pixel stage read the result and the guides. Publish puts the image's slot, the guides' slots and the flag in the apply's copy of the field's frame.
//   GOVERNOR  two timestamps a frame slot around the trace and the denoiser feed gi_pixel_rules.h Governor, which takes the pass from the traced size to half of it on each axis (a quarter of the pixels)
//             when it stays over its cap, and back. Without timestamps the pass stays at the traced size.
// When DLSS Ray Reconstruction takes the frame, Inputs::raw comes from TemporalSystem::RawModes().RtGi(). RtDenoise is skipped and the apply reads the one-sample signal as the
// pixel image with full weight where it traced (gi_pixel_rules.h RawWeight). RawOutput supplies the fallback hit distance. The consumer is registered by the
// apply (GiApply::BeginFrame: denoiser::NoteConsumer(rr::Consumer::kRtGi, ...)); the denoiser history is untouched in a raw frame and starts again when filtering resumes.
// The raw path is allocated and dispatched only when the frame requests it.
//
// IDENTITY. Nothing is made, recorded or bound while the layout has no per-pixel pass (HIGH, OFF, every card without a strong ray tracing tier), and the apply's shader reads nothing of it while the field's frame
// has no kPixelIrradiance. Images go back after kReleaseAfterFrames frames without a run.
//
// MEMORY. 60 bytes a pixel of the pass's image (gi_pixel_rules.h BytesPerPixel: the signal, two depth guides, the normal, the hit image, RtDenoise's four): 119 MiB at a traced 1080 lines, a third of that at
// the reduced size; HeldBytes() is what vram_budget.h's AddHolder asks.
//
// Threading: render thread only, except Initialize and Shutdown (the lifecycle thread, GPU idle and the FrameRing drained).
//
// ===========================================================================

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include <plume_render_interface.h>

#include "denoiser_router.h"
#include "frame.h"
#include "gi_apply_rules.h"
#include "gi_field.h"
#include "gi_frame.h"
#include "gi_pixel_rules.h"
#include "ray_regen_guides.h"
#include "host_passes.h"
#include "rt_denoise.h"

namespace mcla::gpu {

class BindlessHeap;
class CarRtScene;
class CityHitScene;
class CityRtScene;
class Device;
class FrameRing;
class PassTiming;
class RtWorldFrame;
namespace denoiser_capture { class Readback; struct TakeSpec; }
namespace denoiser_replay { class Session; }
namespace denoiser_reference { class Pass; }

class GiPixel {
 public:
  // Everything the pass reads of this frame that the apply already holds.
  struct Inputs {
    uint64_t frame = 0;                              // the apply's frame counter (consecutive frames' histories are valid)
    uint32_t frame_slot = 0;
    const gi::GiFrame* field = nullptr;              // the field's published frame
    const gi_apply::Buffer* rows = nullptr;          // the apply's rows: the field's 20 and its 9
    const gi_apply::Frame* camera = nullptr;         // the camera, the sizes and the light as the apply has them
    uint32_t traced[2] = {0, 0};                     // the occlusion's traced size
    uint32_t render[2] = {0, 0};                     // the picture's size
    uint32_t depth_slot = gi::kNoSlot, normal_slot = gi::kNoSlot, albedo_slot = gi::kNoSlot, lin_slot = gi::kNoSlot;   // the main depth plane, RT1, RT2, the occlusion's linear depth
    uint32_t sample0 = 0;                            // the host sample that is the guest's sample 0
    bool multisampled = false;
    bool raw = false;                                // Ray Reconstruction takes the frame and the effect's switch is on. The pass hands over the raw signal without denoising.
    bool regen = false;
    uint32_t material_slot = gi::kNoSlot;
    float jitter[2] = {};
    std::optional<std::array<float, 2>> capture_jitter;
    float capture_exposure_bias = 1.0f;
    float near_plane = 5.0f, far_plane = 10000.0f;
  };

  GiPixel();
  ~GiPixel();
  GiPixel(const GiPixel&) = delete;
  GiPixel& operator=(const GiPixel&) = delete;

  // After the car scene's own Initialize (its descriptor set exists) and the world frame's, before the host precache starts. Never fails the renderer: where the device cannot trace, or a layout, a shader or
  // RtDenoise cannot be made, available() stays false and the apply never asks.
  void Initialize(Device& device, FrameRing& frames, BindlessHeap& heap, HostPasses& passes, PassTiming& pass_timing, GiField& field, CarRtScene& car_scene, CityRtScene& city_scene,
                  CityHitScene& hit_scene, RtWorldFrame& world);
  // GPU idle and the FrameRing drained, before HostPasses shuts down.
  void Shutdown();
  void FinishCapture();
  bool available() const { return ready_; }

  // The apply, once a frame, before its lookup: decides and prepares. True when the pass runs this frame (RecordTrace and RecordDenoise follow, then Publish).
  bool Begin(const Inputs& in);
  // Produces the filter inputs from the live trace or the active replay feed.
  void RecordInputs(plume::RenderCommandList* list);
  void RecordDenoise(plume::RenderCommandList* list);
  void ReplayResolveBegin(plume::RenderCommandList& list, plume::RenderTexture& texture, plume::RenderFormat format,
                          plume::RenderTextureLayout layout, uint32_t width, uint32_t height, uint32_t samples);
  void ReplayResolveEnd(plume::RenderCommandList& list);
  void ReferenceApplyBegin(plume::RenderCommandList& list, plume::RenderTexture& texture, plume::RenderFormat format,
                           plume::RenderTextureLayout layout, uint32_t width, uint32_t height, uint32_t scale, uint32_t samples,
                           bool composite = false);
  void ReferenceApplyEnd(plume::RenderCommandList& list);
  // Puts the denoised image, its guides and the flag in the apply's copy of the field's frame; false (the frame untouched) when there is no image this frame.
  bool Publish(gi::GiFrame* frame) const;
  bool ran_this_frame() const { return ran_frame_ == frame_; }

  // Returns the current raw one-sample radiance and hit distance for the apply and guide passes. These are valid only after RecordTrace and only in a
  // frame whose plan says raw. Both are in the read state of the graphics and compute stages once RecordDenoise has run.
  struct RawOutput {
    bool valid = false;
    uint64_t frame = 0;                  // the apply's frame counter of the frame it describes (a caller that did not run the pass this frame compares it)
    const HostImage* signal = nullptr;   // RGBA16F, rgb the sample's radiance (the field's units: albedo x it is what the apply adds)
    const HostImage* hit = nullptr;      // RG16F, x the hit distance (gi_pixel_rules.h HitDistance), y the share
    uint32_t width = 0, height = 0;
  };
  RawOutput raw_output() const;

  // Report the submitted route using the frame's actual RR result and update the interval counters.
  void OnPresent(bool used_rr);
  void CapturePresent(uint64_t capture_tag, Device& device, FrameRing& frames);

  uint64_t HeldBytes() const;
  std::string CensusText() const;

 private:
  void RecordTrace(plume::RenderCommandList* list);
  void RestoreLiveRoute();
  void SelectRoute(bool replay_raw);
  void FinishRoute();
  void RecordCapture(plume::RenderCommandList& list);
  const HostImage* RecordRegen(plume::RenderCommandList* list);
  enum Variant : uint32_t { kVPlain = 0, kVMs = 1, kVariantCount = 2 };
  static const char* VariantName(uint32_t variant);
  struct Slot {
    std::unique_ptr<plume::RenderBuffer> rows;
    std::array<std::unique_ptr<plume::RenderDescriptorSet>, 2> set;   // by the depth guide's parity
    std::array<uint64_t, 2> set_key = {0, 0};
  };

  bool MakeLayoutsAndShaders(CarRtScene& scene);
  std::unique_ptr<plume::RenderPipeline> MakePipeline(uint32_t variant);
  plume::RenderPipeline* Pipeline(uint32_t variant);
  bool PipelineReady(uint32_t variant);
  bool EnsureImages(uint32_t width, uint32_t height);
  void PrepareDirection(bool wanted);
  bool EnsureSlot(uint32_t frame_slot);
  void ReleaseImages();
  void RetireSets();
  void ProcessReadback(uint64_t frame, uint64_t generation);
  void LogInterval(uint64_t frame, const std::array<uint32_t, gi_pixel::kStatWords>& delta, uint32_t frames);
  void CountWhy(gi_pixel::Why why) { ++why_counts_[uint32_t(why)]; }

  Device* device_ = nullptr;
  FrameRing* frames_ = nullptr;
  BindlessHeap* heap_ = nullptr;
  HostPasses* passes_ = nullptr;
  PassTiming* pass_timing_ = nullptr;
  GiField* field_ = nullptr;
  CarRtScene* car_scene_ = nullptr;
  CityRtScene* city_scene_ = nullptr;
  CityHitScene* hit_scene_ = nullptr;
  RtWorldFrame* world_ = nullptr;

  bool ready_ = false;
  denoiser::Plan route_plan_;
  denoiser::Outcome route_outcome_;
  denoiser::StartLatch nrd_start_;
  gi_pixel::NrdAttemptCounts nrd_attempts_;
  bool nrd_retry_logged_ = false;
  struct RouteWork {
    uint64_t frame;
    denoiser::Plan plan;
    denoiser::Outcome outcome;
    FrameWork work;
    bool present_seen = false;
  };
  std::optional<RouteWork> route_work_;
  std::optional<denoiser::Result> last_route_;
  std::array<bool, kVariantCount> pipeline_failed_ = {};
  std::array<bool, kVariantCount> listed_ = {};
  plume::RenderDescriptorSetBuilder pass_set_builder_;
  uint32_t rows_index_ = 0, signal_index_ = 0, depth_index_ = 0, normal_index_ = 0, hit_index_ = 0, stats_index_ = 0;
  uint32_t direction_index_ = 0;
  std::unique_ptr<plume::RenderPipelineLayout> layout_;
  std::array<std::unique_ptr<plume::RenderShader>, kVariantCount> shaders_;
  std::array<std::unique_ptr<plume::RenderPipeline>, kVariantCount> pipelines_;
  std::array<Slot, kFramesInFlight> slots_;
  RtDenoise denoise_;
  RayRegenRadiancePass regen_pass_;
  bool regen_initialized_ = false;
  bool regen_ran_ = false;
  rgd::BounceHistoryKey regen_previous_;
  rgd::BounceHistoryKey regen_now_;
  bool regen_motion_ = false;

  // The images: the signal, the depth guide (two, by parity), the view normal guide, the hit image.
  HostImage signal_;
  std::array<HostImage, 2> depth_;
  HostImage normal_;
  HostImage hit_;
  HostImage direction_;
  uint64_t image_serial_ = 0;
  uint32_t image_width_ = 0, image_height_ = 0;
  uint32_t idle_frames_ = 0;
  std::unique_ptr<plume::RenderBuffer> stats_;
  std::unique_ptr<plume::RenderBuffer> readback_;
  std::unique_ptr<denoiser_capture::Readback> denoiser_capture_;
  std::shared_ptr<const denoiser_capture::TakeSpec> capture_spec_;
  std::unique_ptr<class BounceNrdPass> bounce_nrd_;
  std::unique_ptr<denoiser_replay::Session> replay_;
  bool replay_recording_ = false;
  bool replay_feeding_ = false;
  bool replay_resize_ = false;
  std::unique_ptr<denoiser_reference::Pass> reference_;
  bool readback_busy_ = false;
  uint64_t generation_ = 0;
  std::array<uint32_t, gi_pixel::kStatWords> last_words_ = {};
  bool have_last_words_ = false;
  uint64_t next_readback_ = 0;

  // The frame.
  gi_pixel::Plan plan_;
  Inputs in_;
  gi::PixelParams params_;
  static constexpr uint32_t divisor_ = 1;
  uint32_t parity_ = 0;                // the depth guide this frame's trace writes
  bool stats_frame_ = false;
  bool history_ok_ = false;            // this frame may read the last frame's result (Begin: the previous frame at this size, no cut)
  bool ran_since_present_ = false;     // a run since the last guest present (OnPresent counts the frames without one)
  const HostImage* result_ = nullptr;  // the image the apply reads
  uint64_t frame_ = 0;
  uint64_t ran_frame_ = ~uint64_t(0);
  gi_pixel::CameraPose pose_;
  float tan_[2] = {1, 1};
  // the last run's pose and lens: the next frame's history
  bool have_prev_ = false;
  uint64_t prev_frame_ = 0;
  gi_pixel::CameraPose prev_pose_;
  float prev_tan_[2] = {1, 1};
  uint32_t prev_size_[2] = {0, 0};
  uint32_t history_frames_ = 0;

  // The log and the totals.
  bool first_logged_ = false;
  uint64_t frames_run_ = 0, frames_raw_ = 0;
  bool raw_logged_ = false;   // the raw state the log last said (a change is one line)
  std::array<uint64_t, size_t(gi_pixel::Why::kCount)> why_counts_ = {};
};

}  // namespace mcla::gpu
