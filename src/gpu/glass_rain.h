#pragma once
// ===========================================================================
// MCLA GPU renderer -- post-cloud / post-mirror window raindrop replay pass
// ===========================================================================
// Replays the player's xCarGlass (PS_GlassFront / PS_InteriorGlass) meshes at
// the end-of-scene colour resolve, strictly AFTER VolumetricClouds (0x078B0000),
// Volumetrics (street-lamp cones), and MirrorOverlay (side-view mirrors), and
// BEFORE resolve_->Execute (bloom, tone map, upscaler, HUD).
//
// Because xCarGlass draws before 0x078B0000 without writing depth, compositing
// window raindrops in this dedicated host replay pass guarantees:
//   - Raindrops on windshields and side windows render IN FRONT OF volumetric
//     clouds, PBR sky, volumetric lights, and LARecomp's side-view mirrors.
//   - Reverse-Z depth testing (GREATER_EQUAL, depthWrite = false) against
//     main_depth cleanly occludes raindrops behind A-pillars, dashboard,
//     steering wheel, and interior trim.
//   - VolumetricClouds stays strictly at 0x078B0000 with zero regressions on
//     buildings, poles, trees, or volumetric street-lamp light cones.
//
// Threading: render thread for BeginFrame / CaptureDraw / OnResolve / Record;
// Initialize and Shutdown on the lifecycle thread.

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <plume_render_interface.h>

#include "car_paint.h"
#include "car_shadow_map_rules.h"
#include "edram.h"
#include "geometry.h"
#include "host_passes.h"
#include "resolve.h"
#include "temporal_math.h"
#include "viewport.h"

namespace mcla::gpu {

class BindlessHeap;
class Device;
class FrameRing;
class PassTiming;
class UploadRing;

class GlassRainPass {
 public:
  static constexpr uint32_t kTriggerDestination = 0x078B0000;

  GlassRainPass() = default;
  ~GlassRainPass() = default;
  GlassRainPass(const GlassRainPass&) = delete;
  GlassRainPass& operator=(const GlassRainPass&) = delete;

  void Initialize(Device& device, FrameRing& frames, HostPasses& passes, EdramTargets& edram,
                  PassTiming& pass_timing);
  void Shutdown();

  void BeginFrame();

  struct CaptureInput {
    const DrawGeometry* geometry = nullptr;
    uint32_t position_slot = 0;
    uint32_t position_offset = 0;
    uint32_t position_stride = 0;
    plume::RenderFormat position_format = plume::RenderFormat::UNKNOWN;
    plume::RenderViewport viewport{};
    float pos_scale[3] = {1.0f, 1.0f, 1.0f};
    float pos_offset[3] = {0.0f, 0.0f, 0.0f};
    temporal::Mat4 model_to_world;
    temporal::Mat4 model_to_clip;
    temporal::Mat4 palette;
    float cam_pos[3] = {};
    float inv_color_exp_bias = 0.0625f;
    bool is_interior = false;
    car_paint::CarPaintConstants paint_constants{};
  };

  // Returns true if the draw was captured for post-mirror replay (caller should suppress
  // raindrop shading in the guest xCarGlass draw to avoid double-drawing).
  bool CaptureDraw(const CaptureInput& in);

  // Mid-scene depth copy (0x078B0000) arms the pass for the end-of-scene colour copy.
  void OnResolve(const ResolveCache::Summary& summary);
  bool Armed() const { return armed_ && !draws_.empty(); }
  void Disarm() { armed_ = false; }

  // Records all captured window raindrop draws into `colour` depth-tested against `depth`.
  // Returns true when GPU state was changed (caller must ResetListState).
  bool Record(plume::RenderCommandList* list, EdramTargets::Target* colour,
              EdramTargets::Target* depth, UploadRing* upload, uint32_t slot);

 private:
  struct CapturedDraw {
    DrawGeometry geometry;
    uint32_t position_slot = 0;
    uint32_t position_offset = 0;
    uint32_t position_stride = 0;
    car_shadow_map::PositionKind position_kind = car_shadow_map::PositionKind::kNone;
    plume::RenderViewport viewport{};
    float clip_row0[4] = {};
    float clip_row1[4] = {};
    float clip_row2[4] = {};
    float clip_row3[4] = {};
    float world_row0[4] = {};
    float world_row1[4] = {};
    float world_row2[4] = {};
    float obj_row0[4] = {};
    float obj_row1[4] = {};
    float obj_row2[4] = {};
    float cam_pos[4] = {};
    float sun[4] = {};
    float light[4] = {};
    float rain0[4] = {};
    float rain1[4] = {};
    float pt0_pos[4] = {};
    float pt0_col[4] = {};
    float pt1_pos[4] = {};
    float pt1_col[4] = {};
  };

  struct PipelineKey {
    uint8_t pos_kind = 0;
    uint8_t topology = 0;
    uint8_t samples = 1;
    uint16_t stride = 0;
    bool operator==(const PipelineKey&) const = default;
  };
  struct PipelineKeyHash {
    size_t operator()(const PipelineKey& k) const noexcept {
      return (size_t(k.stride) << 16) ^ (size_t(k.samples) << 8) ^ (size_t(k.topology) << 4) ^
             size_t(k.pos_kind);
    }
  };

  plume::RenderPipeline* GetOrCreatePipeline(const PipelineKey& key);

  Device* device_ = nullptr;
  FrameRing* frames_ = nullptr;
  HostPasses* passes_ = nullptr;
  EdramTargets* edram_ = nullptr;
  PassTiming* pass_timing_ = nullptr;

  std::unique_ptr<plume::RenderPipelineLayout> layout_;
  std::unique_ptr<plume::RenderShader> vertex_shader_;
  std::unique_ptr<plume::RenderShader> pixel_shader_;
  std::unordered_map<PipelineKey, std::unique_ptr<plume::RenderPipeline>, PipelineKeyHash> pipelines_;
  std::unordered_set<PipelineKey, PipelineKeyHash> failed_;
  bool ready_ = false;
  bool armed_ = false;
  std::vector<CapturedDraw> draws_;
};

}  // namespace mcla::gpu
