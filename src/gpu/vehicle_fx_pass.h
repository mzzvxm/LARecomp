#pragma once
// ===========================================================================
// MCLA GPU renderer -- light effects fixed to a car
// ===========================================================================
// Draws the meshes and sprites a mod declares for its car (vehicle_fx.h), as the game thread published them for the
// player's car (vehicle_fx::Global).
//
//   WHEN   Scene::OnResolve, at the first copy of the main colour after the game's mid-scene depth copy (every car
//          draw of the frame is in by then), in the play view: after the volumetric light and the sun shafts, before
//          the copy reads the colour, so the bloom and the tone map see the effects.
//   WHERE  into the main colour (HDR) with the main depth bound and tested, never written; additive.
//   POSE   the car's place and the camera are this frame's own, from the player car's draws (car_frame.h): the body
//          matrix is the one most of the body's triangles were drawn with.
//   COST   nothing while no car declares an effect. With one, CarFrame collects the player's draws every frame.
//
// Threading: render thread only. Initialize and Shutdown on the lifecycle thread.
// ===========================================================================

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <plume_render_interface.h>

#include "car_frame.h"
#include "edram.h"
#include "host_passes.h"
#include "resolve.h"
#include "vehicle_fx.h"

namespace mcla::gpu {

class Device;
class FrameRing;
class UploadRing;
class PassTiming;

class VehicleFxPass {
 public:
  // The destination of the game's mid-scene depth copy in the retail build (shafts.h kTriggerDestination).
  static constexpr uint32_t kTriggerDestination = 0x078B0000;

  VehicleFxPass() = default;
  ~VehicleFxPass() = default;
  VehicleFxPass(const VehicleFxPass&) = delete;
  VehicleFxPass& operator=(const VehicleFxPass&) = delete;

  // Never fails the renderer: without its shaders there are no effects (logged).
  void Initialize(Device& device, FrameRing& frames, HostPasses& passes, EdramTargets& edram, PassTiming& pass_timing);
  // GPU idle and the FrameRing drained, before HostPasses shuts down.
  void Shutdown();

  // Scene::BeginFrame: takes the published car. True: CarFrame must collect this car's draws.
  bool BeginFrame();
  // A resolve, after Execute: the mid-scene depth copy arms the draw.
  void OnResolve(const ResolveCache::Summary& summary);
  bool Armed() const { return armed_; }
  void Disarm() { armed_ = false; }

  struct Inputs {
    const car_frame::Frame* frame = nullptr;
    UploadRing* upload = nullptr;
    uint32_t slot = 0;
    float jitter[2] = {0.0f, 0.0f};  // TemporalSystem::FrameJitter
  };
  // `colour` and `depth` are the main view's targets as the copy found them (null: not there). True when the list's
  // state is gone.
  bool Record(plume::RenderCommandList* list, const Inputs& in, EdramTargets::Target* colour, EdramTargets::Target* depth);

 private:
  struct Pictures {
    std::shared_ptr<const larecomp::gpu::vehicle_fx::Asset> asset;  // whose they are
    std::vector<HostImage> images;                                   // one a picture of the asset
    bool uploaded = false;
  };

  std::unique_ptr<plume::RenderPipeline> MakePipeline(uint32_t samples, bool reverse) const;
  plume::RenderPipeline* Pipeline(uint32_t samples, bool reverse);
  bool Upload(plume::RenderCommandList* list, const Inputs& in);

  Device* device_ = nullptr;
  FrameRing* frames_ = nullptr;
  HostPasses* passes_ = nullptr;
  EdramTargets* edram_ = nullptr;
  PassTiming* pass_timing_ = nullptr;
  std::unique_ptr<plume::RenderPipelineLayout> layout_;
  std::unique_ptr<plume::RenderShader> vertex_shader_;
  std::unique_ptr<plume::RenderShader> pixel_shader_;
  std::unordered_map<uint32_t, std::unique_ptr<plume::RenderPipeline>> pipelines_;
  std::unordered_map<uint32_t, bool> listed_;
  Pictures pictures_;
  larecomp::gpu::vehicle_fx::Feed::Car car_;
  larecomp::gpu::vehicle_fx::Geometry geometry_;  // kept for its capacity
  larecomp::gpu::vehicle_fx::Feed::Car held_;  // the last published state, kept through a pause view (BeginFrame)
  bool pause_seen_ = false;
  bool pause_logged_ = false;
  bool wanted_ = false;
  bool armed_ = false;
  bool logged_ = false;
  std::string said_;  // the last reason nothing was drawn, logged once per change

  void Say(const char* why);
};

}  // namespace mcla::gpu
