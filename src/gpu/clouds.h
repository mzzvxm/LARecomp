#pragma once
// ===========================================================================
// MCLA GPU renderer -- volumetric clouds and physically based sky
// By BadassBaboon, from their RealityFX project.
// ===========================================================================
// Renders multi-octave volumetric clouds at the mid-scene depth copy
// (0x078B0000) BEFORE SunShafts::RecordSky() and colour_post capture:
//   1. March   (cs_6_0) -> CloudCur (RGBA16F) + CloudDepth (RG16F)
//   2. Resolve (cs_6_0) -> CloudHist[parity] (RGBA16F temporal reprojection)
//   3. Pano    (cs_6_0) -> CloudPano[parity] (512x128 RGBA16F upper hemisphere)
//   4. Composite (ps_6_0, ONE/SRC_ALPHA) -> main colour target on sky pixels
//
// Cross-platform: uses native hardware Texture3D (64x64x64 Worley volumes)
// and Texture2D bindless descriptors across D3D12, Vulkan, and Metal.
//
// Threading: render thread only; Initialize/Shutdown on lifecycle thread.

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <plume_render_interface.h>

#include "clouds_settings.h"
#include "clouds_textures.h"
#include "clouds_types.h"
#include "constants.h"
#include "edram.h"
#include "frame.h"
#include "host_passes.h"
#include "menu_world.h"
#include "records.h"
#include "resolve.h"
#include "temporal_camera.h"
#include "temporal_identities.h"
#include "volumetrics_camera.h"

namespace mcla::gpu {

class BindlessHeap;
class Device;
class PassTiming;
class UploadRing;

class VolumetricClouds {
 public:
  static constexpr uint32_t kTriggerDestination = 0x078B0000;
  static constexpr uint32_t kPanoWidth = 512;
  static constexpr uint32_t kPanoHeight = 128;
  static constexpr uint32_t kSkyLutWidth = 256;
  static constexpr uint32_t kSkyLutHeight = 128;

  VolumetricClouds() = default;
  ~VolumetricClouds();
  VolumetricClouds(const VolumetricClouds&) = delete;
  VolumetricClouds& operator=(const VolumetricClouds&) = delete;

  void Initialize(Device& device, FrameRing& frames, BindlessHeap& heap, HostPasses& passes,
                  EdramTargets& edram, PassTiming& pass_timing);
  void Shutdown();

  void BeginFrame();
  void OnMainDraw(const temporal::MainMatch& match, const ConstantBanks::Banks& banks,
                  uint64_t vs_identity, uint64_t ps_identity, int32_t exp_bias);
  void OnFogDraw(const ConstantBanks::Banks& banks, uint64_t ps_identity);
  void OnAnchor(const ConstantBanks::Banks& banks);

  // Runs at the mid-scene depth copy (0x078B0000) BEFORE SunShafts::RecordSky().
  bool OnResolve(const ResolveRecord& record, const ResolveCache::Summary& summary,
                 plume::RenderCommandList* list, uint32_t frame_slot, UploadRing& upload);

  // Runs before resolves; composites CloudPano onto the 512x256 dual-paraboloid env map
  // right before it resolves to 0x032E2000 so car paint, chrome, and RT reflections see the clouds.
  bool BeforeResolve(const ResolveRecord& record, plume::RenderCommandList* list);

  // Live native 2D procedural cloud opacity control on MCLA's xSkyhat draws (no shaderpack rebuild needed).
  // Returns false when volumetric clouds are off or native_2d_opacity is 1.0 (hands full control back to game).
  bool NeedsSkyConstantPatch(uint64_t ps_identity, bool mirror) const;
  void PatchSkyConstants(uint64_t ps_identity, uint8_t* host_ps_bank) const;

  void OnPresent();
  void ResetHistory() {
    hist_valid_ = false;
    pano_ready_ = false;
  }

  bool wants_draws() const { return active_this_frame_; }

  // Bindless slot of the current 512x128 upper-hemisphere cloud panorama (kInvalidBindlessSlot if off/not ready).
  uint32_t PanoSlot() const { return pano_ready_ ? pano_[pano_parity_].slot : kInvalidBindlessSlot; }
  float SunOcclusionStrength() const { return settings_.sun_occlusion; }
  // The share of the game's sun glare the clouds toward the sun leave, 1 with the clouds off.
  float SunGlareVisibility() const;
  void GetSunDirection(float out_dir[3]) const {
    out_dir[0] = sky_.sun_dir[0];
    out_dir[1] = sky_.sun_dir[1];
    out_dir[2] = sky_.sun_dir[2];
  }

  uint64_t HeldBytes() const;

 private:
  struct ComputePush {
    uint32_t dim_slots[4];
    uint32_t extra[4];
  };

  struct CompositePush {
    uint32_t slots[4];
    float sizes[4];
    float lin[4];
    float lens[4];
  };
  static_assert(sizeof(CompositePush) == 64);

  struct PbrSkyPush {
    float cam_right[4];
    float cam_up[4];
    float cam_fwd[4];
    uint32_t slots[4];
  };
  static_assert(sizeof(PbrSkyPush) == 64);

  struct SkyCapture {
    bool ever_seen = false;
    float sun_dir[3] = {0.3f, 0.7f, 0.6f};
    float sun_col[3] = {1.0f, 0.95f, 0.85f};
    float moon_dir[3] = {-0.3f, 0.5f, -0.6f};
    float moon_col[3] = {0.35f, 0.48f, 0.72f};
    float moon_vis = 0.0f;
    float sky_zenith[3] = {0.18f, 0.36f, 0.68f};
    float sky_az_west[3] = {0.55f, 0.66f, 0.82f};
    float sky_az_east[3] = {0.55f, 0.66f, 0.82f};
    float az_height = 0.35f;
    float az_strength = 1.0f;
    float cloud_col[3] = {0.85f, 0.88f, 0.92f};
    float sunset_col[3] = {1.0f, 0.45f, 0.18f};
    float top_cloud_col[3] = {1.0f, 0.98f, 0.95f};
    float cloud_threshold = 0.5f;
    float cloud_bias = 0.2f;
    float cloud_shadow_strength = 0.5f;
    float inscattering_range = 1.0f;
    float hdr_exposure = 1.0f;
    float hdr_sun_exposure = 1.0f;
  };

  // Every pipeline the clouds and the sky draw with, listed for the renderer's pipeline builder (host_precache.h):
  // the four compute passes, then each composite per sample count (+ log2 of the count).
  enum Variant : uint32_t {
    kVMarch = 0,
    kVResolve,
    kVPano,
    kVSkyLut,
    kVComposite = 4,
    kVEnvComposite = 8,
    kVSkyComposite = 12,
    kVCover = 16,  // single-sample scene depth
    kVCoverMs,     // multisampled
  };
  bool MakeLayoutAndShaders();
  std::vector<uint32_t> Variants() const;
  std::unique_ptr<plume::RenderPipeline> MakePipeline(uint32_t variant);
  bool Pipeline(std::unique_ptr<plume::RenderPipeline>& slot, uint32_t variant);
  // False while the pipelines of a switch made during play are still being made in the background.
  bool PipelinesBuilt();
  bool EnsurePipelines(uint32_t host_samples);
  bool EnsureBuffers(uint32_t frame_slot);
  bool EnsureTargets(uint32_t march_w, uint32_t march_h, bool want_pano, bool want_clouds, bool want_pbr);
  void ReleaseTargets();
  void NoteSkyDraw(const ConstantBanks::Banks& banks, uint64_t ps_identity);
  void ComputeWeatherWeights(float out_w[6]) const;

  Device* device_ = nullptr;
  FrameRing* frames_ = nullptr;
  BindlessHeap* heap_ = nullptr;
  HostPasses* passes_ = nullptr;
  EdramTargets* edram_ = nullptr;
  PassTiming* pass_timing_ = nullptr;

  CloudNoiseTextures noise_;

  // Compute pipeline layout & shaders
  plume::RenderDescriptorSetBuilder cb_builder_;
  plume::RenderDescriptorSetBuilder uav_builder_;
  std::unique_ptr<plume::RenderPipelineLayout> compute_layout_;
  std::unique_ptr<plume::RenderShader> cover_shaders_[2];
  std::unique_ptr<plume::RenderPipeline> cover_pipelines_[2];
  std::unique_ptr<plume::RenderShader> march_shader_;
  std::unique_ptr<plume::RenderShader> resolve_shader_;
  std::unique_ptr<plume::RenderShader> pano_shader_;
  std::unique_ptr<plume::RenderShader> pbrsky_cs_shader_;
  std::unique_ptr<plume::RenderPipeline> march_pipeline_;
  std::unique_ptr<plume::RenderPipeline> resolve_pipeline_;
  std::unique_ptr<plume::RenderPipeline> pano_pipeline_;
  std::unique_ptr<plume::RenderPipeline> pbrsky_cs_pipeline_;

  // Composite pixel shader & pipelines (indexed by log2(samples): 0=1x, 1=2x, 2=4x, 3=8x)
  std::unique_ptr<plume::RenderShader> composite_shaders_[2];
  std::unique_ptr<plume::RenderPipeline> composite_pipelines_[4];
  std::unique_ptr<plume::RenderShader> env_composite_shaders_[2];
  std::unique_ptr<plume::RenderPipeline> env_composite_pipelines_[4];
  std::unique_ptr<plume::RenderShader> pbrsky_ps_shaders_[2];
  std::unique_ptr<plume::RenderPipeline> pbrsky_ps_pipelines_[4];
  uint32_t env_copies_this_frame_ = 0;  // of the environment map, one after each hemisphere
  bool pipelines_failed_ = false;
  bool layout_ready_ = false;
  bool listed_ = false;  // handed to the builder
  bool built_ = false;   // none of them is still being made

  // Per-frame-slot constant buffers
  std::array<std::unique_ptr<plume::RenderBuffer>, kFramesInFlight> cb_;
  std::array<std::unique_ptr<plume::RenderDescriptorSet>, kFramesInFlight> cb_set_;
  // The panorama's texels around the sun, copied per frame slot and read when the slot comes round.
  std::array<std::unique_ptr<plume::RenderBuffer>, kFramesInFlight> sun_readback_;
  std::array<uint64_t, kFramesInFlight> sun_readback_frame_{};  // the frame that copied, 0: none
  float sun_transmittance_ = 1.0f;

  // Intermediate targets
  HostImage cur_tex_;
  HostImage depth_tex_;
  HostImage mask_tex_;  // which march texels have anything to show (clouds_cover.hlsli)
  HostImage hist_[2];
  HostImage pano_[2];
  HostImage sky_lut_;
  HostImage sky_delta_lut_;
  std::unique_ptr<plume::RenderDescriptorSet> cover_uav_;
  std::unique_ptr<plume::RenderDescriptorSet> march_uav_;
  std::unique_ptr<plume::RenderDescriptorSet> resolve_uav_[2];
  std::unique_ptr<plume::RenderDescriptorSet> pano_uav_[2];
  std::unique_ptr<plume::RenderDescriptorSet> pbrsky_uav_;
  uint32_t march_w_ = 0;
  uint32_t march_h_ = 0;
  uint32_t hist_parity_ = 0;
  uint32_t pano_parity_ = 0;
  bool hist_valid_ = false;
  bool pano_ready_ = false;
  bool pbrsky_ready_ = false;

  // Per-frame state
  clouds::SettingsSnapshot settings_{};
  clouds::Quality last_quality_ = clouds::Quality::kOff;
  bool last_pbr_sky_ = false;
  bool active_this_frame_ = false;
  uint64_t frame_ = 0;
  double last_clock_ms_ = 0.0;
  float last_dt_s_ = 1.0f / 60.0f;
  float cloud_time_s_ = 0.0f;
  float cloud_motion_[3] = {0.0f, 0.0f, 0.0f};
  float prev_world_hour_ = -1.0f;
  uint32_t last_hour_jumps_ = 0;
  bool detail_offset_moved_ = false;
  menu_world::World last_world_ = menu_world::World::kNone;
  float smooth_weather_w_[6] = {};
  bool have_smooth_weather_ = false;

  // Captured game sky, fog, wetness, and wind
  SkyCapture sky_{};
  float prev_detail_offset_[2] = {0.0f, 0.0f};
  bool have_prev_detail_offset_ = false;
  float engine_wind_[2] = {0.86f, 0.51f};
  float wetness_ = 0.095f;
  float fog_col_[4] = {0.5f, 0.55f, 0.65f, 0.0f};
  bool fog_seen_ = false;

  // Camera state (from anchor + live per-frame VS c0-c15 DrawCamera for exact pose & FOV)
  temporal::Camera cam_cur_{};
  temporal::Camera cam_prev_{};
  temporal::Mat4 prev_vp_{};
  bool have_prev_vp_ = false;
  std::optional<volumetrics::DrawCamera> draw_camera_;
  std::optional<volumetrics::DrawCamera> sky_camera_;
  uint8_t sky_camera_samples_ = 0;
  uint32_t draw_camera_reads_ = 0;
  uint64_t draw_camera_bank_ = 0;
  uint8_t draw_camera_samples_ = 0;
  bool draw_camera_confirmed_ = false;
  uint32_t vs_view_inverse_[16] = {};
  uint32_t vs_view_inverse_draws_ = 0;
  int32_t exp_bias_ = 4;
  bool have_cam_ = false;
  bool have_prev_cam_ = false;
  bool first_logged_ = false;
  bool env_first_logged_ = false;
  int32_t last_logged_hour_ = -1;
  int32_t last_logged_weather_ = -1;

  // Diagnostic probe state (logs camera, sky/moon/fog registers, and pre-copy sky/transparent draws)
  uint64_t sky_ps_id_ = 0;
  uint64_t sky_vs_id_ = 0;
  float raw_sky_moon_regs_[5][4] = {};  // PS c79..c83 from the active sky draw
  uint32_t pre_copy_color_only_draws_ = 0;
  uint32_t pre_copy_fog_draws_ = 0;
  uint32_t post_copy_fog_draws_ = 0;
  bool resolve_seen_this_frame_ = false;
  uint64_t recorded_frame_ = 0;  // the frame the clouds were recorded in last
  uint64_t drawn_frame_ = 0;  // the frame the clouds went over the main view last, 0: never
  uint64_t probe_last_frame_ = 0;
  uint64_t probe_last_sky_ps_ = 0;
};

}  // namespace mcla::gpu
