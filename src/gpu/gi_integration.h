#pragma once
// ===========================================================================
// MCLA GPU renderer -- the probe field's integration
// ===========================================================================
// This ties the probe field (gi_field.h) and its apply pass (gi_apply.h) to the RT BOUNCE LIGHT setting and to the frame.
//
//   BeginFrame(frame)   at the scene's frame start, BEFORE GiApply::BeginFrame (which reads GiField::running() to make its wants): reads the setting (gi_setting.h Current: the word, the class, the ray tracing tier,
//                       the gate), tells gi_setting.h whether the field replaced the screen-space bounce light in the last frame (the BOUNCE LIGHT row's "(REPLACED)"), and starts the field's frame with
//                       its inputs: the rung and level, outdoor city eligibility, the camera and light of the last trigger, the city safe range, the bounce light level's strength and the probes' feedback.
//   OnResolve(...)      at the mid-scene depth copy, the FIRST copy of the main view's depth in a frame, BEFORE the occlusion's OnResolve (which asks GiApply::TakeSsgiShare while it plans): notes the world
//                       the frame is in and latches the pose and the light for the next BeginFrame, then, while the field runs, RecordMaintenance, the probe update (SetUpdate), RecordFinish: the order
//                       the field's header fixes. The field is published before the occlusion plans, so the occlusion knows whether the screen-space bounce light may be skipped.
//
// The screen-space bounce fallback and crossfade follow SsgiShareFor and FieldShare in gi_apply_rules.h. It runs at full strength without a field (the setting is off,
// the card cannot trace, or the view lacks the outdoor city inputs or ray tracing structures), at (1 - fade) while the field fades in (0.4 s after it is ready: the
// finest cascade mostly traced; a cut makes it start again) and out (0.5 s where the world stops being usable). At full field strength, the screen-space share is zero. Integration supplies
// two inputs to that decision:
//   * THE WORLD. Play, pause and photo can use the field. The current view must have a published normal and albedo before the field takes any of the bounce share.
//   * THE WATCHDOG. A field that stands but cannot draw its light (GiApply::Starved: no pipeline or camera) must not leave the picture without any bounce light: the field is idled
//     for kStarvedHoldFrames (it fades out, the screen-space bounce light crossfades back) and tried again after.
//
// THE PROBE UPDATE IS A SEAM: SetUpdate gives the integration the function that traces and blends (it is called between RecordMaintenance and RecordFinish, with the update's frame), and says the update
// exists (gi_setting.h NoteUpdateBuilt). Until then, the RT BOUNCE LIGHT row is grey with "(NOT READY)", the setting resolves to off and no field is made. The renderer calls SetUpdate at startup
// where the device can trace and its layouts and shaders exist, with its Record as the update and its OnWant as the want.
// mcla_gpu_rt_gi_dry_run (debug) opens the gate without an update, to run the field's owner and the frame's order alone (nothing traces into the probes: the field never becomes ready, the screen-space bounce
// light stays the source, 75 MiB are held at HIGH on a strong card).
//
// THREADING: render thread only, except SetUpdate (the renderer's start, before the first frame).
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
//
// ===========================================================================

#include <cstdint>
#include <functional>

#include <plume_render_interface.h>

#include "gi_field.h"
#include "gi_setting.h"
#include "pause_world_fx.h"
#include "resolve.h"

namespace mcla::gpu {

class AmbientOcclusion;
class CityRtScene;
class GiApply;

class GiIntegration {
 public:
  // A field this many frames past the last city depth copy expires, including on loading screens.
  static constexpr uint64_t kWorldStaleFrames = 4;
  // After the watchdog (GiApply::Starved) the field idles for this many frames (4 s at 60) and is tried again.
  static constexpr uint64_t kStarvedHoldFrames = 240;

  // Not owned. `city` may be null (no ray tracing structures: no safe range, no field).
  void Initialize(GiField* field, GiApply* apply, AmbientOcclusion* ao, CityRtScene* city);
  void Shutdown();

  // The probe update: called between RecordMaintenance and RecordFinish while the field runs, with the field's update frame (the same table the readers get, the products marked present). Giving
  // one says the update exists; an empty function takes it away.
  using UpdateFn = std::function<void(plume::RenderCommandList* list, uint32_t frame_slot, const gi::GiFrame& update_frame)>;
  // The update's other seam (gi_update.h OnWant): called every frame in BeginFrame, after the setting is read and BEFORE the field's own BeginFrame, with the level the setting comes to (off where the gate is
  // shut). The update asks the ray tracing scene service for the city's structures and hit data with it: without them there is no safe range and the field never starts.
  using WantFn = std::function<void(gi::Level level)>;
  void SetUpdate(UpdateFn update, WantFn want = nullptr);

  // Scene::BeginFrame, before GiApply::BeginFrame. `frame` is the scene's frame serial.
  void BeginFrame(uint64_t frame);
  // Scene::OnResolve, at the main depth copy before AO. Publish only when the current view can apply the result.
  bool OnResolve(const ResolveCache::Summary& summary, plume::RenderCommandList* list, uint32_t frame_slot,
                 gbuffer::PauseFxView view, bool has_planes);

  // Scene, at the anchor draw: the game asked for a camera cut at this frame (cut_request.h). The next BeginFrame hands the field a teleport (GiField::Inputs::cut), once.
  void NoteRequestedCut() { cut_pending_ = true; }

  // What the frame knows (for the tests of the order and the log).
  bool idle_by_watchdog(uint64_t frame) const { return frame < idle_until_; }

 private:
  void LatchPoseAndLight(uint32_t samples);
  void LogDecision(const gi_setting::Decision& decision);

  GiField* field_ = nullptr;
  GiApply* apply_ = nullptr;
  AmbientOcclusion* ao_ = nullptr;
  CityRtScene* city_ = nullptr;
  UpdateFn update_;
  WantFn want_;

  uint64_t frame_ = 0;
  uint64_t trigger_frame_ = 0;       // the last frame whose trigger was seen (once a frame)
  uint64_t world_frame_ = 0;         // ... and the frame the last main view depth copy was seen in
  bool city_view_ = false;
  uint64_t idle_until_ = 0;          // the watchdog's hold: no field before this frame
  uint64_t watchdog_trips_ = 0;
  bool cut_pending_ = false;         // the game asked for a camera cut at the last anchor: the next frame's Inputs say so (once)
  gi_field::RelightDetector relight_;  // the clock's hour jumps and the sun's steps in the outdoor city
  bool relight_pending_ = false;     // the clock and the light both saw an hour jump: the next frame's Inputs say so (kept until a frame with a world, then spent)

  // The last trigger's camera and light (the next frame's Inputs).
  bool have_camera_ = false;
  double camera_[3] = {0, 0, 0};
  bool have_light_ = false;
  float sun_rgb_[3] = {0, 0, 0};
  float ambient_rgb_[3] = {0, 0, 0};
  float sun_sin_elevation_ = 0.0f;

  // The decision last logged (the line is written when it changes).
  bool logged_any_ = false;
  gi::Level logged_level_ = gi::Level::kOff;
  gi::Layout logged_layout_ = gi::Layout::kNone;
  gi_setting::Gate logged_gate_ = gi_setting::Gate::kNoRt;
};

}  // namespace mcla::gpu
