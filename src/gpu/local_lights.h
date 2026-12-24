#pragma once
// ===========================================================================
// MCLA GPU renderer -- the deferred local light pass
// ===========================================================================
// THE SKELETON of the deferred lights: at the game's mid-scene depth copy (the trigger), AFTER the ambient occlusion's apply and BEFORE the sun shafts, the volumetric light and the game's own light
// volumes and glows, one scissored additive draw per light adds the light to the main view's colour. A pixel takes `albedo x lit weight x LightTerm(light, surface)` where the surface is the
// G-buffer's (RT1 world normal, RT2 albedo and lit weight, RT3 class where the stage writes it) and the main depth, the camera the AO's trigger camera (the frame's own pose where the vertex
// constants hold it), the light a row of the frame's GpuLight buffer and the term hlsl/light_laws.hlsli's law: the city's units, so a lamp added here is the lamp the game's grid draws.
//
// WHAT IT NEEDS, and what it makes the others do: the G-buffer's normal and albedo planes (GBuffer::Want(kLocalLights): the sidecar is made only while this runs), the shared screen products' camera
// (ScreenShared::Want(kLocalLights, lin_depth): the AO runs its depth chain for it when it is off), and, with the frame's lights as a source, the light manager (LightManager::Want). Nothing
// is made, bound or drawn while mcla_gpu_local_lights is off: the G-buffer has no consumer from it, the manager no consumer, the scene's draws are the game's.
//
// (local_lights_sources.h has the story and the budgets): the pass is also fed the police light bars (the game's own state of each lamp: its flash), the other cars' headlights the forward
// headlight stage does not light (small spot lights), the cars' brake / tail / turn / reverse lamps (small red and orange lights) and the lamps of the mods the camera is not over (outside the
// mod's rectangle no grid lights them); one budget a class and a tier (the light shadows' level words), 32 in all. The cars come from the light manager's car lights (the points of all 19 kinds;
// the manager is told the camera so that it keeps the cars nearest to it), the mods from mod_light_source.h's built sets.
//
// local light replay (headlight_pass_rules.h has the story, the A/B, the identity rule and the retirement gate): the frame's headlights, the lights of the cars the rig lights, are lit by this pass WITH THEIR SHADOWS:
// a light's ShadowRef (its views of the shadow atlas, one for each headlamp of a car the three level table gives views to) is read through the ONE lookup (hlsl/light_shadow_lookup.hlsli, the lit
// shaders' plane lookup: four texel rows read at the receiver's own plane, with the surface's geometric normal taken from the depth plane's pixel quad) from the frame's view table, which is written after the lights' rows of the buffer; the atlas is the bindless depth plane the replay recorded THIS frame, just before.
// mcla_gpu_headlight_pass (forward | pass | both) switches the forward headlight stage off and this pass on for them (the A/B), and the pass then lights what the forward stage leaves out: the
// 62 lit shaders it does not edit, the cars' paint and pedestrians.
//
// Vehicle underglow (neon_light.h, local_lights_sources.h) illuminates the ground, kerbs, walls and nearby cars.
// It uses the game's colour and pulse (read after the game's update in hooks/neon_light.cpp) and is on by default. The NEON LIGHT row
// (mcla_gpu_neon_light: auto | off | on, `auto` is on for a discrete card, gpu_class.h Effect::kNeonLight) runs the pass for the neon whatever mcla_gpu_local_lights says, as the headlight route does for the
// headlights, and puts the neon source in (the mask's range stays 0..63: kSourceNeon is not a bit of the debug setting). The G-buffer's planes are wanted only while a car with a lit neon is in the
// table the hook fills (and a second after the last: no sidecar made and unmade at a pulse's dark half), so a player without a neon car pays nothing; the manager is not needed. The budget is the
// nearest few neon cars, each as a whole tube of two to four lights (light_budget.h NeonRow, by the LIGHT SHADOWS level), after the police and the mods in the pass's 32.
//
// Police, rear, mod and neon vehicle lamps have no shadow views. The pass reads street-lamp shadowing separately from the game's grid.
// The pass is exposed through NEON LIGHT and the headlight route, with additional controls in the debug menu.
//
// The G-buffer has a fixed cost in the main view while the planes are requested.
// Per-tube batching avoids a worst case of four full-screen draws when the chase camera is inside the tube's light range.
//
// PlanDraws and hlsl/local_light_ps.hlsl implement the changes below. Local light tests compare the output and draw count.
// mcla_gpu_local_lights_cost_off disables the reach test with bit 1, tube batching with bit 2 and the donor cap with bit 4.
//   1. the pixel shader reads the depth and tests whether any light of the draw reaches the pixel BEFORE it reads RT1, RT2 and RT3 (the laws are 0 at and beyond the range, so the pixels it spares
//      are the ones the planes-first order read three planes of and then discarded; in the chase view about two thirds of the picture, the sky and the far houses among them);
//   2. a car's neon tube (2 to 4 omni lights of one car) is ONE draw: the pixel reads the planes once and sums the lights, the scissor is the union of their rectangles (each rectangle holds its
//      light's whole sphere, so the pixels the union adds take nothing from that light): 4 draws, 4 blends a lit pixel, become 1.
//
// The neon contact controls use ContactDonors in local_lights_rules.h and LpContactDonors in hlsl/local_light.hlsli.
// Without the donor cap, every light in the tube marches the depth buffer. With the cap,
// lights (one draw) used to march the picture's depth for each light, up to 20 reads a pixel; a pixel now marches for the two strongest lights only and each other light takes the answer of the
// marched one nearest to it along the tube (up to 10 reads: 61 % of them with four lights, 73 % with three, nothing changes with one or two; on the pixels the term shuts partly the light is 3.1 % /
// 1.4 % wrong on average, measured against the full term on random cars with vents). mcla_gpu_local_lights_cost_off bit 4 takes the cap off (the A/B of its cost).
//
// THE LAMP A/B (local_lights_rules.h has the story): one mod lamp (lights.bin) through the game's grid (A), through this pass with the grid's copy OFF (B, mcla_gpu_local_lights_ab = 2), and through
// neither (the control, 1). The A/B's lamps are read from the mod loader's published set (mod_light_source.h) whatever the sources mask says; mod_lights.cpp builds the grid with them off.
//
// SETTINGS (settings_gpu.h, all debug only but NEON LIGHT): mcla_gpu_neon_light (the player setting, auto | off | on, live), mcla_gpu_neon_light_gain (neon gain, 1, up to 4), mcla_gpu_neon_light_reach (reach scale, 1), and mcla_gpu_neon_light_tuned (off restores the original falloff),
// mcla_gpu_local_lights (the pass, default off, live), mcla_gpu_local_lights_sources (a sum: 1 the frame's surface lights, 2 a test lamp, 4 police,
// 8 the cars' head lamps the forward stage does not light, 16 the cars' rear lamps, 32 the mods' lamps outside their grid; default 0), mcla_gpu_local_lights_ab (0 grid, 1 nowhere, 2 pass;
// restart), mcla_gpu_local_lights_gain (a multiplier, 1), mcla_gpu_local_lights_car_gain (the cars' lights' look, a multiplier, 1), mcla_gpu_headlight_pass (forward | pass | both, live;
// pass and both route headlights here independently of mcla_gpu_local_lights), mcla_gpu_local_lights_cost_off (live mask for disabling the listed optimizations),
// and mcla_gpu_neon_contact (live, enabled by default).
//
// BINDING: its own pipeline layout (the host passes' four bindless texture sets at spaces 0-3, the buffer of the header and the lights at (t0, space4), the push block at (b0, space5)), a buffer and
// a descriptor set per frame in flight, written at the trigger. The pipelines (one per host sample count, RGBA16F colour, blend ADD) are made on first use: the first frame with the pass on stutters.
//
// Logs (info, "[local-lights]"): the first frame the pass runs (lights, size, samples, the camera used, the units), every 600 frames the frames run, the lights drawn and why frames did not run
// (no G-buffer, no camera, no lights, no pipeline), and a line when the units' vote changes.
// Threading: render thread only; Initialize and Shutdown on the lifecycle thread (GPU idle).
//
// The larecomp_local_lights_test target checks the local light rules.
// RT2 stores albedo before the game's baked occlusion is applied, so deferred lamps can be brighter than the game's grid in creases and under overhangs.
//
// The pass uses four texture sets, a raw buffer set at space 4, and a push block at space 5. It reads the main depth
// after the AO apply.
//
// mod_lights.cpp publishes the built lamp sets to the light manager.
// Neon inputs and coverage:
// The game supplies the points of each neon tube (neon_light.h).
//
// The G-buffer hold uses neon_light.h kHoldFrames. The neon law falls to zero with zero slope at its range.
// The pass requests G-buffer planes for a lit tube that can reach the previous frame's camera frustum, widened by a quarter.
// The previous-frame frustum allows a one-frame delay when a tube comes into view.
// Vehicle lights and mod lamps:
// A point of kind 8 near a headlamp is excluded from the police-light selection (local_lights_sources.h kPoliceNearHeadlamp).
//
// ScissorOfLight uses a full-frame draw when the camera is within a light's reach. The pass caps the total at 32 lights.
//
// The manager uses its most recent camera reference to rank the cars, limited to eight.
// The deferred pass lights mod lamps outside the grid's area of coverage. The grid takes over inside the set's rectangle.
//
// The light shadow level words map to Level::kMedium, kHigh and kUltra. Off and medium use the smallest tier.
// Deferred headlights:
// The deferred pass multiplies the headlight term by exposure, height factor and gain. The headlight colour already carries the night factor.
//
// The replay leaves the atlas readable by the pixel and compute stages (shadow_atlas.h EndRecord).
// The pass reads depth from the atlas through the bindless texture set.
// The forward stage uses the last frame's maps, remapped to current lights. The deferred pass uses the current frame's maps.
// An edge on a moving caster can therefore differ by a frame between paths.
// The forward path uses a camera-facing geometric normal; the deferred pass uses the G-buffer normal.
// The paths can differ on bumpy or two-sided surfaces.
//   HP5  SELF LIGHT: a car's own headlights light its own bonnet and the pass now reaches the cars (the forward stage never lit the player's paint): the near fade (0.8 m, +1.5 m) is the law's; a
//        the bonnet receives shadows from the car's own body.
//   HP6  THE COST: one scissored draw per headlight (a spot of 70 m reach: a large rectangle) with the lookup (16 taps where the four outer taps disagree) for the lights with views (2 / 2 / 3 cars at
//        the three levels), and the G-buffer planes while HEADLIGHTS is enabled.
//   HP11 THE OCCLUSION: the forward stage's light is in the main colour when the ambient occlusion applies (it can darken it in a crease), the pass adds its light AFTER the apply (nothing darkens
//        it): a difference of the two pictures in creases and under overhangs that is the pass's choice (the same as the lamp A/B's); the identity rule's per pixel share will show it.
// ===========================================================================

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include <plume_render_interface.h>

#include "constants.h"
#include "edram.h"
#include "frame.h"
#include "headlight_pass_rules.h"
#include "host_passes.h"
#include "light_frame.h"
#include "local_lights_rules.h"
#include "local_lights_sources.h"
#include "pause_world_fx.h"
#include "resolve.h"

namespace mcla::gpu {

namespace gi_bounce {
struct Pair;
}  // namespace gi_bounce


class AmbientOcclusion;
class GiApply;
class VirtualBounce;
class BindlessHeap;
class Device;
class FrameRing;
class GBuffer;
class LampShadows;
class LightManager;
class PassTiming;
class RtLights;
class ScreenShared;

class LocalLights {
 public:
  LocalLights() = default;
  ~LocalLights();
  LocalLights(const LocalLights&) = delete;
  LocalLights& operator=(const LocalLights&) = delete;

  // Never fails the renderer: the layout, shaders and pipelines are made when the setting is first on.
  void Initialize(Device& device, FrameRing& frames, BindlessHeap& heap, HostPasses& passes, EdramTargets& edram, PassTiming& pass_timing);
  // GPU idle and the FrameRing drained, before HostPasses and the BindlessHeap shut down.
  void Shutdown();
  // At the renderer's start: the pass's pipeline for the sample counts the start draws at, and for the one sample of an upscaler, made on the builder's thread while the game loads.
  void Prewarm(const std::vector<uint32_t>& sample_counts, plume::RenderFormat format);

  // The owners of what it reads (not owned; null: that part is missing and the pass does not run).
  void SetGBuffer(GBuffer* gbuffer) { gbuffer_ = gbuffer; }
  void SetScreenShared(ScreenShared* screen) { screen_ = screen; }
  void SetAmbientOcclusion(AmbientOcclusion* ao) { ao_ = ao; }
  void SetLightManager(LightManager* manager) { manager_ = manager; }
  // street lamp shadows (lamp_shadows.h): the street lamps' provider. While mcla_gpu_lamp_shadows is on the pass runs (it needs the G-buffer's planes for them) and takes the picked
  // lamps' lights from it as handed over lights, with the lamps' table of shadow views in its buffer: a lamp the game lights has its shadowed share taken away (a negative colour: the blend is ADD),
  // a lamp the pass owns is multiplied by the visibility. Null (the default): no lamp is looked at.
  void SetLampShadows(LampShadows* lamps) { lamp_shadows_ = lamps; }
  // local light ray tracing (rt_lights.h): the ray traced visibility of the top K lights. While mcla_gpu_rt_lights wants it the pass hands it the nearest street lamps for their rays before it selects its
  // lights, lets it pick the top K of the selection and annotate it (a light with a channel reads its visibility ON TOP OF the atlas's), traces and filters the visibility just before the buffer is built, and reads
  // the images in the pixel shader. Null (the default) or not wanted: nothing of it exists and the pass is what it was.
  void SetRtLights(RtLights* rt_lights) { rt_lights_ = rt_lights; }
  // SampleRtLights updates ray-traced light demand. SetRtRawMode allows the pass to read unfiltered visibility for Ray Reconstruction.
  // Set the raw mode before OnResolve based on the pass's demand and the frame's denoiser mode.
  bool SampleRtLights();
  bool rt_lights_wanted() const;
  const HostImage* CaptureShadowDistance() const;
  void SetRtRawMode(bool raw);
  void SetFrameJitter(const float (&jitter)[2]) { frame_jitter_ = {jitter[0], jitter[1]}; }

  // The Scene opened a frame's first list, BEFORE the G-buffer's and the shared products' own BeginFrame (they read the wants it makes): reads the settings, makes the wants and forgets
  // the last frame's votes.
  void BeginFrame(gbuffer::PauseFxView pause_fx);
  // True while the pass is on: the Scene feeds it the main view's draws.
  bool wants_draws() const { return enabled_ && planes_wanted_; }
  // A prepared draw of the main view (`colour`: it writes the main colour) with its constant banks, before the draw is recorded: votes the frame's units (PS c63.w and c56). Until the trigger.
  // `shared` and `reads_grid`: a draw whose shader reads the street lamp grid also says where the grid's textures are.
  void OnMainDraw(const ConstantBanks::Banks& banks, bool colour, const SharedConstants* shared, bool reads_grid);
  // At every resolve, after the AO's apply: `gbuffer_published` is the G-buffer's own answer for this resolve (it was the trigger and the planes were published). Records the pass then and
  // returns true (the caller's list state is gone). `frame_slot` is the frame's slot of the upload ring and of this class's buffers.
  bool OnResolve(const ResolveRecord& record, const ResolveCache::Summary& summary, plume::RenderCommandList* list, bool gbuffer_published, uint32_t frame_slot, VirtualBounce* composite = nullptr, GiApply* gi = nullptr);
  // Set the screen-space bounce capture pair (gi_bounce_carrier.h) before OnResolve. A non-null pair applies to that call only.
  // lights it carries. The pass then draws the lights it does NOT carry (the probe field's, the per-pixel pass's, the switched-off groups', the ones too dark to light anything) first, makes the "before" capture through
  // `pair->capture_before`, draws the pair's lights, and returns; the Scene makes the "after" capture. With no light outside the pair the capture is made just ahead of the first draw, as it was ahead of the pass.
  void SetLightsPair(const gi_bounce::Pair* pair) { pair_ = pair; }
  // A guest present: the interval line.
  void OnPresent();
  void ResetPresetHistory();

  uint64_t HeldBytes() const;

 private:
  std::array<float, 2> frame_jitter_{};
  enum class Skip : uint32_t { kNoPlanes, kNoCamera, kNoTarget, kNoLights, kNoPipeline, kNoBuffer, kRecorded, kCount };
  struct Slot {
    std::unique_ptr<plume::RenderBuffer> buffer;
    std::unique_ptr<plume::RenderDescriptorSet> set;
  };

  // Whether a neon car is lit and has a light that can reach a pixel of the picture, by the last frame's camera (neon_light.h LitNow): what makes the neon ask for the planes.
  bool NeonLightReachesPicture();
  bool EnsureResources();
  bool EnsureSlot(uint32_t frame_slot);
  plume::RenderPipeline* PipelineFor(plume::RenderFormat format, uint32_t samples);
  // Called on the builder's thread or on the render thread: the layout and the shaders live until Shutdown has stopped the builder.
  std::unique_ptr<plume::RenderPipeline> MakePipeline(plume::RenderFormat format, uint32_t samples);
  void Count(Skip why) { ++counts_[size_t(why)]; }
  void LogInterval(bool say);

  Device* device_ = nullptr;
  FrameRing* frames_ = nullptr;
  BindlessHeap* heap_ = nullptr;
  HostPasses* passes_ = nullptr;
  EdramTargets* edram_ = nullptr;
  PassTiming* pass_timing_ = nullptr;
  GBuffer* gbuffer_ = nullptr;
  ScreenShared* screen_ = nullptr;
  AmbientOcclusion* ao_ = nullptr;
  LightManager* manager_ = nullptr;
  const gi_bounce::Pair* pair_ = nullptr;  // Handed for one OnResolve (SetLightsPair)
  LampShadows* lamp_shadows_ = nullptr;
  RtLights* rt_lights_ = nullptr;

  // the settings of this frame
  bool enabled_ = false;
  uint32_t sources_ = 0;
  larecomp::gpu::local_lights::Ab ab_ = larecomp::gpu::local_lights::Ab::kGrid;
  float gain_ = 1.0f;
  float car_gain_ = 1.0f;
  uint32_t cost_off_ = 0;  // mcla_gpu_local_lights_cost_off (local_lights_rules.h kCostOff*): the savings switched OFF for the A/B (0: all on)
  bool pbr_on_ = true;      // PBR level 1: mcla_gpu_pbr: the lights the pass owns are shaded by the physically based model (hlsl/pbr_brdf.hlsli); off: the first model. Live
  bool contact_on_ = true;  // mcla_gpu_neon_contact: a neon light is shut out of the car's own panels (the contact term), live
  larecomp::gpu::local_lights::Tier tier_ = larecomp::gpu::local_lights::Tier::kMedium;  // the budgets' tier: the light shadows' level
  larecomp::gpu::headlight_pass::Route route_ = larecomp::gpu::headlight_pass::Route::kForward;  // Selects the forward or deferred headlight route (mcla_gpu_headlight_pass).
  bool keep_forward_ = true;  // Last logged value of mcla_gpu_headlight_pass_keep_forward.
  bool planes_wanted_ = false;
  bool garage_ = false;  // the G-buffer's planes and the shared depth are wanted this frame (the setting is on, or the route's headlights are, or a neon car is lit and has a light that can reach the picture)
  // NEON LIGHT (mcla_gpu_neon_light resolved for this card) is on; a car with a lit neon is in the hook's table and one of its lights can reach the picture (held neon_light.h kHoldFrames after the last one: neon_hold_); the gain; the frame's cars.
  bool on_for_lights_ = false;  // the pass runs for its own setting or the headlight route (not for NEON LIGHT alone): the interval line is always said then
  bool neon_on_ = false;
  bool neon_active_ = false;
  uint32_t neon_hold_ = 0;
  float neon_gain_ = 1.0f;
  float neon_reach_scale_ = 1.0f;  // mcla_gpu_neon_light_reach (debug)
  bool neon_tuned_ = true;         // mcla_gpu_neon_light_tuned (debug: false is the look before the retune)
  std::vector<larecomp::gpu::neon_light::NeonCar> neon_cars_;

  // resources
  plume::RenderDescriptorSetBuilder set_builder_;
  std::unique_ptr<plume::RenderPipelineLayout> layout_;
  std::array<std::unique_ptr<plume::RenderShader>, 2> shaders_;  // one sample, multisampled
  struct PipelineEntry {
    plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
    uint32_t samples = 1;
    std::unique_ptr<plume::RenderPipeline> pipeline;
  };
  std::vector<PipelineEntry> pipelines_;  // one per (colour format, host samples) met: in practice RGBA16F at the host's MSAA level
  bool resources_failed_ = false;
  bool pipelines_failed_ = false;
  std::array<Slot, kFramesInFlight> slots_;

  // the frame
  larecomp::gpu::local_lights::UnitsVote votes_;
  bool trigger_seen_ = false;
  larecomp::gpu::local_lights::GpuLampGrid lamp_grid_;  // this frame's street lamp grid, from the first draw that read it
  bool lamp_grid_logged_ = false;
  uint64_t frame_ = 0;
  std::vector<larecomp::gpu::Light> extras_;
  larecomp::gpu::local_lights::Candidates candidates_;  // the cars' and the mods' lights of the frame (ranked, the unseen left out)
  std::array<uint8_t, larecomp::gpu::local_lights::kBufferAlloc> scratch_{};

  // the log
  std::array<uint64_t, size_t(Skip::kCount)> counts_{};
  uint64_t frames_run_ = 0;
  uint64_t lights_drawn_ = 0;     // the lights that were in a draw with a rectangle (a draw may sum a car's tube: draws_)
  uint64_t draws_ = 0;            // The draw calls made
  uint64_t pixels_scissored_ = 0;  // the draws' rectangles' areas summed
  uint64_t frames_own_pose_ = 0;
  std::array<uint64_t, larecomp::gpu::local_lights::kSourceClassCount> class_drawn_{};  // lights taken, by SourceClass
  std::array<uint64_t, larecomp::gpu::local_lights::kSourceClassCount> class_cut_{};    // wanted and cut by the class's budget or the pass's 32
  uint64_t cars_seen_ = 0;                                                               // sum over the frames of the cars the manager held
  uint64_t neon_lit_ = 0;       // over the interval: the neon cars lit (placed, bright, near, in the budget), and the ones dim, not placed, too far, cut
  uint64_t neon_dim_ = 0;
  uint64_t neon_unplaced_ = 0;
  uint64_t neon_far_ = 0;
  uint64_t neon_cut_ = 0;
  uint64_t neon_bodies_checked_ = 0;
  uint64_t neon_bodies_missing_ = 0;
  bool neon_body_missing_logged_ = false;
  bool neon_body_ready_logged_ = false;
  uint64_t neon_frames_ = 0;    // frames with a neon light drawn
  larecomp::gpu::neon_light::Space neon_space_ = larecomp::gpu::neon_light::Space::kNone;  // how the last placed tube was read
  uint64_t shadowed_lights_ = 0;  // Local light replay: lights drawn that had views of the atlas (the lookup ran for them), summed over the interval
  uint64_t shadow_views_ = 0;     // ... and the views of those lights
  uint64_t shadow_frames_ = 0;    // frames the table was written
  uint64_t lamp_lights_ = 0;      // Street lamp shadows: street lamp lights drawn with the lamps' table (summed over the interval)
  uint64_t lamp_frames_ = 0;      // ... and the frames the lamps' table was written
  bool first_logged_ = false;
  std::array<uint32_t, 4> last_units_bits_{};
  bool units_logged_ = false;
  bool no_pipeline_logged_ = false;
};

}  // namespace mcla::gpu
