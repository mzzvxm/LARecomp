#pragma once
// ===========================================================================
// MCLA GPU renderer -- the renderer: root of ownership and lifecycle
// ===========================================================================
// Owns every GPU object of the process through its components, and fixes the
// order they are created and destroyed in:
//
//   Initialize:  Device -> FrameRing -> BindlessHeap -> GuestLayout ->
//                ShaderStore -> Samplers -> Pipelines -> UploadRing ->
//                GeometryCache -> EdramTargets -> HostPasses -> ResolveMemory ->
//                ResolveCache ->
//                TextureCache -> VideoMemoryBudget -> Scene -> SwapChain -> PresentPass ->
//                OverlayRenderer -> GpuTiming -> FrameCapture -> RenderThread
//   Shutdown:    RenderThread stopped (deadline) -> FrameValidator::Finish ->
//                Scene::Finish -> MemoryCensus::Finish -> GuestMemory
//                (callback unregistered) -> FrameRing::WaitIdle (drains every
//                retirement, running release actions while everything they
//                name is alive) -> FrameCapture -> GpuTiming -> OverlayRenderer
//                -> PresentPass -> SwapChain -> VideoMemoryBudget -> TextureCache ->
//                ResolveCache ->
//                ResolveMemory -> HostPasses ->
//                EdramTargets -> GeometryCache -> UploadRing ->
//                Pipelines -> Samplers -> ShaderStore -> GuestLayout ->
//                BindlessHeap -> FrameRing -> Device
//
// Members are declared in creation order, so the destructor (which calls
// Shutdown) cannot release a component while one built on it is alive. After
// the drain the GPU is idle, so components destroy their objects directly.
// If the render thread does not stop in time, nothing is destroyed: the thread
// may still be using any of it (the module never deletes the Renderer).
//
// After Initialize, the components belong to the render thread: it is the
// only thread that records, submits, presents or retires. Other threads talk
// to the renderer only through the command stream (records written by the
// guest capture) and a few atomics (resize request, shutdown), so the renderer
// needs no global lock -- unlike reblue's VideoState mutex, which exists
// because it records on several guest threads.
//
// A guest frame is recorded into one frame slot from its first scene record
// (draw, clear, resolve, tiling) to its kPresent, whose present pass goes into
// the same list; OpenFrameList opens it. Presents come from two
// places: the guest's D3DDevice_Swap (a kPresent record) and the render
// thread's idle tick while the guest does not swap (OnIdle; 21.2 "Present sem
// swap do guest"), which never presents while a guest frame is open -- the
// overlay then waits for the guest's present. Both run ExecutePresent.
// ===========================================================================

#include <atomic>
#include <chrono>
#include <optional>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "ao.h"
#include "capture.h"
#include "capture_readback.h"
#include "title_puddle_capture.h"
#include "car_dump.h"
#include "car_frame.h"
#include "headlight_rig.h"
#include "mirror_glass.h"
#include "car_rt_scene.h"
#include "car_rt_refl.h"
#include "city_hit_scene.h"
#include "city_rt_scene.h"
#include "city_rt_shadow.h"
#include "rt_lights.h"
#include "rt_scene_service.h"
#include "car_selfrefl.h"
#include "car_shadow_map.h"
#include "mirror_overlay.h"
#include "glass_rain.h"
#include "vehicle_fx_pass.h"
#include "mirror_view.h"
#include "lamp_shadows.h"
#include "local_shadow.h"
#include "shadow_atlas.h"
#include "descriptors.h"
#include "device.h"
#include "display_refresh_rules.h"
#include "dlss_frame_generation.h"
#include "edram.h"
#include "flicker_probe.h"
#include "frame.h"
#include "frame_generation.h"
#include "frame_layers.h"
#include "frame_trace.h"
#include "hitch.h"
#include "geometry.h"
#include "guest_memory.h"
#include "hdr_scene.h"
#include "hdr_tonemap.h"
#include "hud_map_hold.h"
#include "host_passes.h"
#include "gi_apply.h"
#include "vpl.h"
#include "gi_field.h"
#include "gi_integration.h"
#include "gi_pixel.h"
#include "gi_update.h"
#include "layout.h"
#include "light_manager.h"
#include "local_lights.h"
#include "memory_census.h"
#include "occlusion.h"
#include "overlay.h"
#include "pass_timing.h"
#include "perf_markers.h"
#include "pipelines.h"
#include "post.h"
#include "present.h"
#include "present_schedule.h"
#include "render_scale.h"
#include "render_thread.h"
#include "resolve.h"
#include "resolve_memory.h"
#include "samplers.h"
#include "scene.h"
#include "shaders.h"
#include "gbuffer.h"
#include "rr_guides.h"
#include "screen_shared.h"
#include "ssr.h"
#include "shafts.h"
#include "clouds.h"
#include "volumetrics.h"
#include "volumetrics_inputs.h"
#include "swap_chain.h"
#include "temporal.h"
#include "textures.h"
#include "timing.h"
#include "ui_fade.h"
#include "upload.h"
#include "validation.h"
#include "vram_budget.h"
#include "fg_xess_frame_inputs.h"

namespace rex {
struct NativeWindow;
}

namespace mcla::gpu {
enum class XessProxyFailure : uint8_t;

enum class ResizeSource : uint8_t;

class Renderer final : public RenderThread::Executor {
 public:
  struct Options {
    Device::Options device;
    SwapChain::Options swap_chain;
  };

  // Render thread wakes this often with no command; see OnIdle.
  static constexpr std::chrono::milliseconds kIdlePeriod{16};
  // A guest that swapped this recently drives presentation by itself.
  static constexpr std::chrono::milliseconds kGuestActiveWindow{100};
  static constexpr std::chrono::milliseconds kStopDeadline{2000};
  // The longest a guest present may take after ReleaseGuest for the next one to release early.
  static constexpr std::chrono::microseconds kEarlyReleaseMaxTail{1000};

  Renderer() : validator_(shaders_), scene_(shaders_), census_(guest_memory_) {}
  const Device& device() const { return device_; }
#if defined(_WIN32)
  uint32_t composed_present_ceiling() const {
    return composed_present_ceiling_.load(std::memory_order_relaxed);
  }
#endif
  ~Renderer() override;
  Renderer(const Renderer&) = delete;
  Renderer& operator=(const Renderer&) = delete;

  bool Initialize(const rex::NativeWindow& window, const Options& options,
                  std::shared_ptr<OverlayChannel> overlay_channel,
                  std::shared_ptr<OverlayHost> overlay_host);

  // Main thread, after Initialize, with the guest not drawing yet (before it is launched): attaches
  // the shader packs in `folder` (the shader_pack_dir cvar replaces it) and starts the pipeline
  // persistence and precache against them (shaders.h: the renderer starts without a pack when none
  // is in place). True when the packs are attached, also when they were already.
  bool AttachShaderPacks(const std::filesystem::path& folder);
  // Any thread.
  bool shader_packs_attached() const { return shaders_.attached(); }

  // Any thread.
  void BeginShutdown();
  static bool ShuttingDown() { return shutting_down_.load(std::memory_order_acquire); }
  // Lifecycle thread. Implies BeginShutdown. Pass fast_exit only for the process-lifetime renderer.
  bool Shutdown(bool fast_exit = false);

  // Where the guest capture writes. Valid after Initialize, for the life of
  // the renderer.
  CommandStream& stream() { return thread_.stream(); }
  // Any thread.
  void RequestResize(ResizeSource source) {
    resize_requests_.fetch_or(static_cast<uint8_t>(source), std::memory_order_release);
  }
  void RequestCapture() { capture_.Request(); }
  void RequestTextureDump() { textures_.RequestDump(); }
  void RequestTextureDumpAll() { textures_.RequestDumpAll(); }
  void RequestTextureReload() { textures_.RequestReload(); }
  // Any thread: trace the guest frame after the next present (frame_trace.h).
  void RequestTrace() { trace_.RequestNext(); }

  // Any thread: how far the render thread got, for the "GPU is hung" report
  // (gpu.h OnGuestGpuHangCheck).
  struct FenceProgress {
    uint64_t records_executed = 0;
    uint64_t fences_published = 0;
    uint32_t last_fence = 0;
  };
  FenceProgress fence_progress() const {
    return FenceProgress{records_executed_.load(std::memory_order_relaxed),
                         fences_published_.load(std::memory_order_relaxed),
                         last_fence_.load(std::memory_order_relaxed)};
  }

 private:
  enum class PresentSource : uint8_t { kGuest, kIdle };

  // Once the main shader pack is attached, in Initialize or in AttachShaderPacks.
  void OnShaderPackAttached();

  void Execute(const RecordHeader& header, const uint8_t* payload) override;
  enum class MapRecord { kLive, kDeferred, kHeld };
  void ExecuteProfiledRecord(const RecordHeader& header, const uint8_t* payload,
                             MapRecord map_record = MapRecord::kLive);
  void ExecuteRecord(const RecordHeader& header, const uint8_t* payload, MapRecord map_record);
  bool HandleHudMapRecord(const RecordHeader& header, const uint8_t* payload);
  void FlushHudMapRecords(MapRecord map_record);
  void OnIdle() override;
  void OnRenderThreadExit() override;
  void AbandonShutdownFrame();
  int64_t DeferredDue() const override { return deferred_.pending ? deferred_.due : 0; }
  void RunDeferred() override { FlushDeferredPresent(/*wait=*/false); }
  // The swap chain's present of a submitted frame, and what follows it for a guest frame:
  // the presentation's statistics for the scheduled presents and the present observer.
  // `target` the frame's plan (0 = none), `due` the time it was held to (0 = none).
  // `latency_frame` the frame the reducer's present markers name (latency::DetachRenderFrame).
  // `prior_deadline_wait` is the time this frame spent waiting for its predecessor's deadline.
  void PresentNow(uint32_t image, PresentSource source, int64_t target, int64_t due,
                  int64_t ready, uint64_t guest_present, uint64_t update_seq, uint64_t latency_frame,
                  latency::FrameId xell_frame, PresentPath path, int64_t prior_deadline_wait = 0
#if defined(LARECOMP_GPU_HAS_METAL)
                  , const metal_frame_log::Token& metal_log = {}
#endif
                  );
  void ReportDroppedPresents(uint64_t count) const;
  // A held present (deferred_) goes out: at once, or with `wait` not before its time.
  // With `measure_deadline_wait`, returns QPC ticks spent waiting up to that deadline.
  int64_t FlushDeferredPresent(bool wait, bool measure_deadline_wait = false);
  void ExecuteFence(const FenceRecord& record);
  // After a draw ran, while a burst of new textures is on (TextureCache::prefetching): looks at
  // the draw records already published behind it, up to the frame's present and
  // kPrefetchAheadDraws of them, and offers their textures to the decode pool
  // (TextureCache::Prefetch). Each record is looked at once.
  void PrefetchTextures(const RecordHeader& executing);
  // The guest frame's open list, opening it (and starting the frame's
  // timestamps and the scene's frame) on the first scene record. Null when the
  // device is lost.
  plume::RenderCommandList* OpenFrameList();
  void AdvanceFrame();
  void ReadCityTiming(uint32_t slot);
  void TraceHitch(const GuestHitchTiming& guest, uint32_t slot);
  // With mcla_gpu_batch_draws: submits the frame's list so far, unfenced, and
  // continues in a new one (frame.h).
  void MaybeFlushBatch();
  // The open guest frame goes to the GPU without a present pass (nothing to
  // present into), then the ring moves on.
  void SubmitFrameWithoutPresent();
  void ExecutePresent(PresentSource source);
  bool WantsSwapChainVsync() const;
  bool RebuildSwapChain();
#if defined(_WIN32)
  void UpdateComposedPresentCeiling();
#endif
  // HDR10 only, once per present: this frame's levels to the present pass and the overlay, and the
  // display's metadata when the peak moved.
  void UpdateHdr();
  // Before each present: the aspect ratio the picture is shown at. A guest frame that had a 3D scene
  // is shown at the window's (mc_engine/display/ultrawide.h), the game's own 16:9 stays for the others; an
  // idle present shows the last guest frame, so it keeps that frame's choice.
  void UpdateDisplayAspect();

  // mcla_gpu_frame_generation is live (frame_generation.h). At a frame boundary, with the HDR
  // setting's check, the setting and what the runtime says are compared with whether it runs, and a
  // difference is switched at once: SwitchFrameGeneration makes the swap chain again on the present
  // queue (on) or on the render queue (off) with the pacer paused. True when the swap chain was
  // changed. Render thread.
  bool ApplyFrameGenerationSetting();
  bool SwitchFrameGeneration(FrameGeneration::Change change);
  // DLSS frame generation (dlss_frame_generation.h), the same live setting: switched on, the swap
  // chain is made again as Streamline's proxy chain (the plugin loaded, the DXGI factory's wrapper
  // on D3D12) and the real frame is presented as ever on the render queue, with the extra inputs
  // recorded after the present pass (RecordPresentPass); switched off, it is made again plain after
  // the plugin is unloaded. `resize`: the switch off is for a change of the window's size, which the
  // proxy chain is not resized through. True when the swap chain was changed.
  bool SwitchDlssFrameGeneration(DlssFrameGeneration::Change change, bool resize);
  // The present of a guest or idle frame while frame generation runs: the real frame (and, when the
  // frame can be generated, the generated one) painted into a pair of present images and handed to the
  // pacer, which presents them (ExecutePresent's second half).
  void ExecutePresentGenerated(PresentSource source);
  // True when the pair holds a generated image as well as the real one.
  bool RecordGeneratedPresent(plume::RenderCommandList* list, uint32_t slot,
                              const FrameGeneration::Pair& pair, PresentSource source);
  // The present pass and the overlay into a present image (a colour target that the pacer reads next).
  void DrawPresentInto(plume::RenderCommandList* list, uint32_t slot, HostImage& target,
                       uint32_t width, uint32_t height);

  // At a frame boundary, recover a lost chain or apply the live HDR and frame-generation settings
  // in that order. True when the swap chain changed. Render thread.
  bool ApplySwapChainSettings();
  // Debug test at a frame boundary. Drops the native chain once after both queues drain.
  bool MaybeForceSwapChainLoss();
  bool RecoverSwapChain();
  // Apply the live mcla_gpu_hdr choice and display support at this frame boundary.
  bool ApplyHdrSetting();
  bool SwitchHdr(PresentOutput desired, const std::string& why);
  bool WantsSdrTransport() const;
  bool PrepareSdrTransportImage();
  void BeginPresentTarget(plume::RenderCommandList& list, plume::RenderTexture* target,
                          plume::RenderFramebuffer* framebuffer);
  void EndPresentTarget(plume::RenderCommandList& list, plume::RenderTexture* target,
                        plume::RenderFramebuffer* framebuffer);
  bool SwitchXessProxy(bool on);
  bool DrainXellForChainChange();
  void FailXessProxy(XessProxyFailure failure);
  // After the swap chain was made again (a switch, or recovering a lost chain): the passes use the
  // set for its format, the HDR scene (layers, float scene, tone map) comes up or goes down with it,
  // the sizes are published, the metadata is sent again.
  void AdoptSwapChain();
  // The scene half of the HDR output on the frame layers: makes the HdrScene and the HdrToneMap the
  // first time and wires them in. `layers_ok`: the frame layers run. False (logged) when they
  // cannot, with the layers off: the HDR output then shows the front buffer (stage 1).
  bool SetUpHdrScene(bool layers_ok);
  // The HUD fade (ui_fade.h, ui_fade.cpp), at a frame boundary on the render thread, next to
  // ApplySwapChainSettings: follows mcla_cin_hud_alpha (a change moves over the seconds SetUiAlphaFade
  // left, or at once), asks for the frame layers and has the present compose them while the alpha
  // is below 1 or the layer is armed (ArmUiLayer), and gives the alpha to the layers' consumers.
  // At alpha 1 with nothing armed it is a cvar read and a compare. True when what the present shows
  // changed (the layers went on or off, or the alpha moved), so that an idle present shows it.
  bool ApplyUiFade();
  // Loads the shader variant pack (the HDR scene's tone map, the bloom's Gaussians at a render scale)
  // beside the main pack when it is not loaded yet (a no-op without a main pack or once loaded; logs
  // when there is none).
  void LoadShaderVariants();
  void RecordPresentPass(plume::RenderCommandList* list, uint32_t slot, uint32_t image,
                         PresentSource source);
  void ReportFrameStats();
  uint64_t capture_preset_generation_ = ~uint64_t{0};
  // the city ray tracing's census, one line every kCityCensusPresents presents (the interval of the car self-reflection's census) when any of its parts has text:
  // the structures and the hit data's pool (CityRtScene), the traced shadows (CityRtShadow) and the ray tracing scene's wants (RtSceneService). Called by ReportFrameStats.
  void ReportCityCensus();
  // Once, on the render thread, after the device was found lost (Device::CheckLost logged the reason
  // and the call that met it, from whichever thread): the renderer's own state at the loss and the
  // passes recorded for the frames that were in flight, with timing or crash diagnostics on.
  void ReportDeviceLost();
  // In the present pass, once the last guest memory it reads has been read: lets the
  // guest go on while this thread submits and presents (mcla_gpu_present_release).
  void ReleaseGuest();

  GuestMemory guest_memory_;  // attaches on first use; detached after the render thread stops
  Device device_;
  FrameRing frames_;
  BindlessHeap heap_;
  GuestLayout guest_layout_;
  ShaderStore shaders_;
  FrameValidator validator_;  // render thread; reads shaders_; on with mcla_gpu_validate
  TemporalSystem temporal_;   // render thread; the temporal upscalers' groundwork (temporal.h)
  AmbientOcclusion ao_;       // render thread; screen-space ambient occlusion (ao.h)
  SunShafts shafts_;          // render thread; screen-space sun shafts (shafts.h)
  VolumetricClouds clouds_;   // render thread; volumetric clouds (clouds.h)
  VolumetricsInputs vol_inputs_;  // render thread; the volumetric light's street lamps and headlights (volumetrics_inputs.h); before it: it outlives it
  Volumetrics volumetrics_;   // render thread; volumetric light: lamp and headlight beams, haze, sun through the cascades (volumetrics.h)
  GBuffer gbuffer_;           // render thread; the G-buffer's sidecar and debug view (gbuffer.h; debug-only settings in this branch)
  VirtualBounce vpl_;
  GiApply gi_apply_;          // render thread; the probe field's apply (gi_apply.h): the field's bounce light, and the screen-space bounce light's share; it holds pointers to the AO, the shared products and the G-buffer: Shutdown stops it first
  GiField gi_field_;          // render thread; the probe field's owner (gi_field.h): textures, windows, weights; the apply reads it (SetGiField); Shutdown stops the apply first
  GiUpdate gi_update_;        // render thread; the probe field's update (gi_update.h): the rays of the probes and their blend; it holds pointers to the field, the car scene, the city scene, the scene service and the world frame: Shutdown stops it with the integration
  RtLights rt_lights_;        // render thread; the ray traced visibility of the top K lights (rt_lights.h, debug only): the light pass runs it (SetRtLights); it holds pointers to the car scene, the world frame and the scene service: Shutdown stops it before them
  GiPixel gi_pixel_;          // render thread; the probe field's per-pixel detail pass (gi_pixel.h): ULTRA on a strong ray tracing card; the apply runs it (SetGiPixel); it holds pointers to the field, the car scene, the city scene, the hit data, the world frame and the light manager: Shutdown stops it before them
  GiIntegration gi_integration_;  // render thread; the setting, the field's frame and its trigger work, the watchdog (gi_integration.h); holds pointers to the field, the apply, the AO and the city scene
  RrGuides rr_guides_;        // render thread; DLSS Ray Reconstruction's guide pass, run by the temporal system's upscale (rr_guides.h); it holds a pointer to the G-buffer: Shutdown stops it first
  ScreenReflections ssr_;     // render thread; screen-space reflections (ssr.h; off by default); it holds pointers to the AO, the shared products and the G-buffer: Shutdown stops it first
  ScreenShared screen_;       // render thread; the shared screen products: the AO's depth chain published, the Hi-Z, the debug view (screen_shared.h); the AO holds a pointer to it: Shutdown stops the AO first
  CarSelfRefl car_refl_;      // render thread; the car paint's self-reflection history (car_selfrefl.h, a debug-only prototype)
  CarDump car_dump_;          // render thread; the debug dump of one frame's cars (car_dump.h)
  CarFrame car_frame_;        // render thread; the player car's draws of every frame a car effect asks for them (car_frame.h)
  MirrorGlass mirror_glass_;  // render thread; the side mirrors' glass found among the car's draws on any card (mirror_glass.h, debug only); a listener of car_frame_: declared after it, gone before it
  HeadlightRig headlights_;   // render thread; the cars' headlights as lights for the lit shaders at night (headlight_rig.h)
  ShadowAtlas shadow_atlas_;  // Render thread. Shared shadow atlas (shadow_atlas.h). It outlives the headlight replay provider.
  LampShadows lamp_shadows_;  // render thread; the street lamps' shadows (lamp_shadows.h, mcla_gpu_lamp_shadows): a provider of the shared atlas, drawn by the replay, read by the deferred light pass
  LocalShadow local_shadow_;  // render thread; the headlight shadow maps (local_shadow.h), recorded at the history trigger before the car shadow map's and the AO's passes
  LocalLights local_lights_;  // render thread; the deferred local light pass (local_lights.h, mcla_gpu_local_lights): reads the G-buffer, the shared screen products, the AO's camera and the light manager
  LightManager light_manager_;  // render thread; the passive light manager (light_manager.h, mcla_gpu_lights_census): one frame of the lights, checked against the consumers'
  CarShadowMap car_shadow_;   // render thread; the player car's sun shadow map, recorded at the history trigger before the AO's passes (car_shadow_map.h)
  MirrorView mirror_view_;    // render thread; the shared rear view (mirror_view.h, mcla_gpu_mirror_view, debug): the mirror phase's draws drawn into a small image of its own, stamped into the HUD's rectangle
  MirrorOverlay mirror_overlay_;  // render thread; the side mirrors' glass drawn again with a lookup into the view's picture (mirror_overlay.h, mcla_gpu_mirror_overlay, debug): reads mirror_view_, mirror_glass_ and car_frame_
  GlassRainPass glass_rain_;      // render thread; post-cloud / post-mirror window raindrop replay pass (glass_rain.h)
  VehicleFxPass vehicle_fx_;      // render thread; a car's light effects (vehicle_fx_pass.h)
  CarRtScene car_rt_;         // render thread; the player's car as ray tracing structures (car_rt_scene.h), where the device has them
  CarRtRefl car_rt_refl_;     // render thread; the player car's ray traced self-reflection pass (car_rt_refl.h), reads car_rt_ (car_rt_scene.h)
  CityRtScene city_rt_;       // render thread; the city's geometry as ray tracing structures (city_rt_scene.h), joins car_rt_'s top level
  CityHitScene city_hit_;     // render thread; the city's hit data (texture coordinates, materials) in the GPU: the pool the structures are built over (city_hit_scene.h)
  RtSceneService rt_scene_;   // render thread; who wants the ray tracing scene and what its top level holds, car or no car (rt_scene_service.h)
  RtWorldFrame rt_world_;     // render thread; the world's rows and the lamps of every frame that has a top level, car or no car: t10 and t11 of car_rt_'s set (rt_world_frame.h); it holds pointers to the AO, the car frame, the shared products and the city scene: Shutdown stops it first
  CityRtShadow city_shadow_;  // render thread; the city's ray traced sun shadows (city_rt_shadow.h), recorded by the occlusion's passes (ao.h)
  Scene scene_;               // render thread; the replay (holds no GPU object of its own)
  FrameTrace trace_;          // render thread; diagnostic dumps of chosen frames
  MemoryCensus census_;       // render thread; diagnostic, reads guest_memory_
  Samplers samplers_;
  Pipelines pipelines_;
  UploadRing upload_;
  GeometryCache geometry_;  // reads guest memory through guest_memory_
  EdramTargets edram_;
  GuestOcclusion occlusion_;  // render thread; the guest's occlusion queries (occlusion.h)
  HostPasses passes_;       // layout and vertex shader of the full-screen passes
  ResolveMemory resolve_memory_;  // what resolves write, as guest bytes
  ResolveCache resolve_;    // resolve products (owns their textures and views)
  std::vector<uint8_t> hud_map_records_;
  std::optional<ResolveCache::HudMapCopy> hud_map_copy_;
  view_hold::MapSample hud_map_capture_{};
  std::optional<view_hold::MapSample> hud_map_sample_;
  int64_t hud_map_deadline_ = 0;
  uint64_t hud_map_written_ = 0;
  uint32_t hud_map_owner_ = 0;
  bool hud_map_buffering_ = false;
  bool hud_map_has_draw_ = false;
  bool hud_map_seen_ = false;
  TextureCache textures_;   // textures decoded from guest memory
  VideoMemoryBudget vram_;  // releases what is unused when video memory runs short
  SwapChain swap_chain_;
  bool xess_proxy_failed_ = false;
  PresentPass present_;     // the guest's front buffer on the window
  PostAa post_;             // the scene's anti-aliasing before the UI
  FrameLayers layers_;      // the frame's scene and UI as two layers (HDR output, frame generation)
  HdrScene hdr_scene_;      // HDR10: the two layers composed at the present
  HdrToneMap hdr_tone_;     // HDR10: the tone map drawn again, the scene above paper white
  FrameGeneration fg_;      // FSR 3.1 frame generation and its pacer (frame_generation.h)
  DlssFrameGeneration dlssg_;  // DLSS frame generation through Streamline (dlss_frame_generation.h)
  XessFrameInputs xess_inputs_;
  FlickerProbe flicker_probe_;  // diagnostic, mcla_gpu_flicker_probe
  OverlayRenderer overlay_;
  GpuTiming timing_;
  PassTiming pass_timing_;  // per-pass GPU time, mcla_gpu_pass_timing
  PerfMarkers markers_;     // profiler labels, mcla_gpu_perf_markers
  FrameCapture capture_;
  TitlePuddleCapture title_puddle_capture_;
  RenderThread thread_;

  std::shared_ptr<OverlayHost> overlay_host_;
  // The native renderer lives for the process. Capture waits also read this flag.
  inline static std::atomic<bool> shutting_down_{false};
  std::atomic<uint8_t> resize_requests_{0};  // ResizeSource bits since the last present
  bool initialized_ = false;
#if defined(LARECOMP_GPU_HAS_METAL)
  bool metal_session_total_logged_ = false;
#endif
  bool validate_ = false;       // mcla_gpu_validate, read at Initialize
  bool teardown_diagnostics_ = false;
  uint32_t batch_draws_ = 0;    // mcla_gpu_batch_draws, read at Initialize
  bool profile_records_ = false;  // mcla_gpu_scene_profile: CPU per record type (thread_load.h)
  bool present_nowait_ = false;   // mcla_test_present_nowait, read at Initialize
  std::optional<PresentPath> last_present_path_;
  PresentDrops present_drops_;
  bool release_early_ = false;    // mcla_gpu_present_release, read at Initialize
  // The last HDR10 metadata given to the swap chain (UpdateHdr).
  bool hdr_metadata_sent_ = false;
  plume::RenderHdrMetadata hdr_metadata_;
  PresentOutput present_output_ = PresentOutput::kSdr;  // adopted mode, retained across chain loss
  HostImage sdr_transport_image_;
  bool sdr_transport_image_failed_ = false;
  float sdr_transport_white_ = 0.0f;
  // The HUD fade (ApplyUiFade): the move in progress, the cvar's value last seen, whether this asked
  // for the frame layers, and whether the present composes them for it (false while they cannot be
  // made: the picture then stays as the game draws it).
  UiFadeFollower ui_fade_;
  bool ui_fade_layers_ = false;
  bool ui_fade_composing_ = false;
  // When the game's first present was seen, for HideBootUi (SecondsNow); 0 before it.
  double first_present_seconds_ = 0.0;
  // Inside ExecutePresent: OpenFrameList then must not switch the output (the back buffer is
  // acquired).
  bool presenting_ = false;
  // The last attempt to recover a lost swap chain, retried at most once a second.
  std::chrono::steady_clock::time_point swap_chain_retry_{};
  bool swap_chain_lost_logged_ = false;
  bool forced_swap_chain_loss_ = false;
  // The internal resolution scale chosen at Initialize from the swap chain's size. It is the start's:
  // the temporal system follows the settings and the window from there (temporal.cpp
  // ReadRenderScale; edram.h SetScales).
  RenderScaleChoice render_scale_;
  bool check_release_ = false;    // mcla_gpu_present_release_check, read at Initialize

  // Render thread only.
  // The sequence of the guest's present while it is executed and the guest is still waiting
  // for it; 0 once released, and for an idle present.
  uint64_t release_sequence_ = 0;
  // The previous guest present's work after the release point took no longer than
  // kEarlyReleaseMaxTail (so the guest runs ahead of this thread by that much at most).
  bool tail_short_ = false;
  bool tail_open_ = false;
  std::chrono::steady_clock::time_point tail_start_{};
  // Scheduled presents (gpu.h SetNextPresentTarget): the due time of the guest
  // present being executed (0 = none), and a guest frame that is submitted and
  // waits for its time. The render thread loop presents it then (RunDeferred),
  // executing the next frame's records meanwhile; the next present, a rebuild or
  // the shutdown present it first.
  int64_t present_target_ = 0;
  bool present_skipped_refresh_ = false;
  uint64_t present_update_seq_ = 0;
  bool present_xell_paced_ = false;
  bool frame_generation_waits_for_xell_ = false;
  bool xess_chain_drain_ = false;
  // Capture mode: the tag of the guest present being executed (gpu.h SetNextPresentTag), 0 = none, and the take's readback
  // (capture_readback.h).
  uint64_t present_tag_ = 0;
  CaptureReadback capture_readback_;
  struct DeferredPresent {
    bool pending = false;
    uint32_t image = 0;
    int64_t target = 0;  // the frame's plan
    int64_t due = 0;     // when it goes out (present_schedule.h Due)
    int64_t ready = 0;
    uint64_t guest_present = 0;
    uint64_t update_seq = 0;
    uint64_t latency_frame = 0;
    latency::FrameId xell_frame;
    PresentPath path = PresentPath::kDefault;
    int64_t prior_deadline_wait = 0;
#if defined(LARECOMP_GPU_HAS_METAL)
    metal_frame_log::Token metal_log;
#endif
  };
  DeferredPresent deferred_;
  PresentSchedule schedule_;
  std::chrono::steady_clock::time_point pacing_refresh_poll_{};
#if defined(__APPLE__)
  std::chrono::steady_clock::time_point metal_auto_refresh_poll_{};
#endif
  DisplayRefreshCache pacing_refresh_cache_;
  bool pacing_refresh_warning_ = false;
  uint8_t pacing_phase_mode_ = 0;
#if defined(_WIN32)
  bool may_use_composed_copy_ = false;
  std::chrono::steady_clock::time_point composed_monitor_poll_{};
  std::atomic<uint32_t> composed_present_ceiling_{0};
  int64_t last_composed_present_ = 0;
#endif
  uint64_t early_releases_ = 0;
  uint64_t released_accesses_ = 0;  // check_release_: guest memory accesses after the release
  uint64_t presented_ = 0;
  uint64_t guest_presents_ = 0;
  uint64_t guest_frames_ = 0;  // kPresent records executed, presented or skipped
  hitch::Cadence guest_cadence_;
  hitch::Cadence render_cadence_;
  hitch::RateLimit hitch_limit_;
  std::optional<hitch::Frame> pending_hitches_[kFramesInFlight];
  uint64_t hitch_last_cycles_ = 0;
  uint64_t hitch_idle_cycles_ = 0;
  uint64_t hitch_wait_cycles_ = 0;
  uint64_t hitch_present_cycles_ = 0;
  uint64_t hitch_io_us_ = 0;
  uint64_t hitch_shader_us_ = 0;
  uint64_t hitch_city_read_us_ = 0;
  uint64_t idle_presents_ = 0;
  uint64_t skipped_ = 0;
  bool device_lost_reported_ = false;  // ReportDeviceLost has run
  uint64_t overlay_draws_ = 0;
  // Records executed since the last stats line, by RecordType.
  uint64_t records_[size_t(RecordType::kCount)] = {};
  // Fence records that arrived while the retired fence was not held (logged
  // once): nothing was published for them.
  uint64_t fences_not_held_ = 0;
  // PrefetchTextures: the ring position it has looked up to, and how many draws between the
  // executing one and that position it has offered.
  // CHECK: both are guesses (a burst is 66-280 textures over a few hundred draws), and the cost
  // of the scan (a hash and a table probe per fetch of each draw, once per draw) is not measured.
  static constexpr uint32_t kPrefetchAheadDraws = 384;
  static constexpr uint32_t kPrefetchScanRecords = 64;
  uint64_t prefetch_position_ = 0;
  uint32_t prefetch_ahead_ = 0;
  // PrefetchTextures ran for the last draw: when the burst ends the position and the count are
  // dropped, so the next burst starts from the record it is on (a count kept across the gap would
  // claim draws the look never reached).
  bool prefetch_live_ = false;
  bool guest_has_presented_ = false;
  // Written by the render thread, read by any thread (fence_progress).
  std::atomic<uint64_t> records_executed_{0};
  std::atomic<uint64_t> fences_published_{0};
  std::atomic<uint32_t> last_fence_{0};
  std::chrono::steady_clock::time_point last_guest_present_{};
};

}  // namespace mcla::gpu
