// MCLA GPU renderer -- the renderer and the module entry points. See
// renderer.h and gpu.h.

#include "renderer.h"
#include "gfx_preset_apply.h"
#include "graphics_support.h"
#include "env_hold_link.h"

#include "cpu_timing.h"
#include "crash_options.h"
#include "driver_module_pin.h"
#include "os/process_uptime.h"

#include "mc_engine/cinematic/capture_mode.h"
#include "settings/immortal.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <cstdlib>
#include <functional>
#include <format>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <utility>


#include "settings/larecomp_settings.h"
#include "mc_engine/modloader/mod_session_setting.h"
#include "render_wait_rules.h"
#include <rex/logging/log_category.h>
#include <rex/kernel/title_runtime.h>
#include <rex/platform/native_window.h>
#include <rex/platform/process.h>
#include <rex/ui/ui_system.h>
#include <rex/xenos/register.h>

#include "backend.h"
#include "device_fault_format.h"
#include "display_refresh.h"
#if defined(__APPLE__)
#include <plume_apple.h>
#endif
#include "present_rules.h"
#include "draw_decode.h"
#include "draw_state.h"
#include "frame_generation_switch.h"
#include "fg_xess_multiplier.h"
#include "gpu.h"
#include "gi_setting.h"
#include "citypack/pack_format.h"
#include "guest_capture.h"
#include "hdr.h"
#include "native_gfx/guest/guest_fence.h"
#include "native_gfx/guest/occlusion.h"
#include "native_gfx/guest/vblank_probe.h"
#include "native_gfx/nocp/guest_gpu.h"
#include "native_gfx/nocp/nocp_driver.h"
#include "renderer_choice.h"
#include "renderer_generated_args.h"
#include "choice_box.h"
#include "renderer_fallback.h"
#include "rt_bench.h"
#include "rt_tier.h"
#include "shutdown_rules.h"
#include "swap_chain_rules.h"
#include "side_view_ui_map.h"
#include "native_window.h"
#include "performance_card.h"
#include "ray_regen.h"
#include "temporal_dlss.h"
#include "thread_load.h"
#include "latency.h"  // after the others: keeps this hunk apart from the neighbouring includes
#include "mc_engine/display/display_mode.h"
#include "mc_engine/display/ultrawide.h"
#include "watch.h"
#if defined(LARECOMP_GPU_HAS_METAL)
#include "metal_compile_counts.h"
#include "metal_log_contract.h"
#include "metal_hitch_sampler.h"
#include "mc_engine/keyboard_native.h"
#include "view_context.h"
#endif

#if defined(LARECOMP_GPU_HAS_VULKAN)
namespace mcla::gpu::backend::vulkan {
bool DrainRetainedWindowQueues(plume::RenderCommandQueue* render_queue,
                                plume::RenderSwapChain* swap_chain, std::chrono::milliseconds limit);
}
#endif

namespace {

// D3DDevice_BlockOnFence calls that found their fence pending, and the time
// they waited (gpu.h NoteGuestFenceWait); taken by the stats line.
std::atomic<uint64_t> g_fence_waits{0};
std::atomic<uint64_t> g_fence_wait_ns{0};
// D3DResource_Lock calls, and those on a resolve destination (gpu.h
// OnGuestLock); taken by the stats line.
std::atomic<uint64_t> g_guest_locks{0};
std::atomic<uint64_t> g_guest_locks_on_destinations{0};
// The swap chain's size (width << 32 | height), set at Initialize and after
// each rebuild, for gpu.h PreviewRenderScale; 0 before.
std::atomic<uint64_t> g_window_size{0};

// gpu.h SetPresentObserver.
std::atomic<mcla::gpu::PresentObserver> g_present_observer{nullptr};
// gpu.h SetNextPresentTarget: the due time OnGuestSwap hands the next present.
std::atomic<mcla::gpu::PresentTarget> g_next_present_target{};
// The render thread publishes whether scheduled guest presents can currently
// enforce their deadlines. The game thread falls back to its own limiter when
// a guest frame cannot be presented.
mcla::gpu::PresentPacingAvailability g_guest_presenting;
std::atomic<uint64_t> g_next_present_update{0};
// gpu.h SetNextPresentTag (capture mode): the tag OnGuestSwap hands the next present.
std::atomic<uint64_t> g_next_present_tag{0};

void PublishWindowSize(uint32_t width, uint32_t height) {
  g_window_size.store(uint64_t(width) << 32 | height, std::memory_order_relaxed);
}

// The folder the app wants the shader packs in (gpu.h SetShaderPackFolder); empty: the default.
std::filesystem::path& g_shader_pack_folder = larecomp::Leak<std::filesystem::path>();
// The app's say on attaching the packs that are in place at Startup (gpu.h SetShaderPackGate).
std::function<bool()>& g_shader_pack_gate = larecomp::Leak<std::function<bool()>>();
// The app's say on the city pack (gpu.h SetCityPackHooks): set before Startup, read on the render thread. Never destroyed, like the gate above.
mcla::gpu::CityPackHooks& g_city_pack_hooks = larecomp::Leak<mcla::gpu::CityPackHooks>();

// Times each renderer shutdown stage. Stage() ends the previous stage and
// starts the next one. Done() ends the last. Slow stages are logged at info
// and the rest at debug. Only the shutdown thread writes these timings.
//
// It also publishes where the shutdown is (gpu.h ReadShutdownProgress), for the close watchdog: a close whose renderer is moving, or is inside
// the driver's own teardown call, is not hung (close_watchdog.h, VK-SLOW-CLOSE). The published values are plain atomics read by one other
// thread; a read that catches a stage change half done names a neighbouring stage, which the watchdog's line can afford.
constexpr int kShutdownNotStarted = 0;
constexpr int kShutdownRunning = 1;
constexpr int kShutdownFinished = 2;
std::atomic<int> g_shutdown_state{kShutdownNotStarted};
std::atomic<const char*> g_shutdown_stage{nullptr};  // static text
std::atomic<bool> g_shutdown_driver_call{false};
std::atomic<int64_t> g_shutdown_moved{0};  // steady_clock ticks of the last change of stage

int64_t SteadyTicks() {
  return std::chrono::steady_clock::now().time_since_epoch().count();
}

void WaitForPresentDeadline(int64_t due) {
  const mcla::gpu::hitch::Scope timing(mcla::gpu::hitch::Event::kPace);
  if (mcla::gpu::render_wait::ShouldSpin(larecomp::settings::render_wait_mode.Get())) {
    mcla::gpu::WaitUntilQpc(due);
  } else {
    mcla::gpu::BlockUntilQpc(due);
  }
}

class ShutdownClock {
 public:
  ShutdownClock() { Publish(kShutdownRunning, nullptr, false); }

  // `driver_call`: the stage is one call into the graphics driver, which returns by itself (the device's own release), so the close
  // watchdog gives it more time than a stage of ours that may be waiting for something that never comes.
  void Stage(const char* what, bool driver_call = false) {
    End();
    current_ = what;
    Publish(kShutdownRunning, what, driver_call);
  }

  void Done() {
    End();
    current_ = nullptr;
    Publish(kShutdownFinished, nullptr, false);
  }

 private:
  void End() {
    const auto now = std::chrono::steady_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_).count();
    if (current_ && ms >= 250) {
      REXLOG_INFO("[gpu] shutdown: {} took {} ms", current_, ms);
    } else if (current_) {
      REXLOG_DEBUG("[gpu] shutdown: {} took {} ms", current_, ms);
    }
    last_ = now;
  }

  static void Publish(int state, const char* stage, bool driver_call) {
    g_shutdown_stage.store(stage, std::memory_order_relaxed);
    g_shutdown_driver_call.store(driver_call, std::memory_order_relaxed);
    g_shutdown_moved.store(SteadyTicks(), std::memory_order_relaxed);
    g_shutdown_state.store(state, std::memory_order_release);
  }

  const char* current_ = nullptr;
  std::chrono::steady_clock::time_point last_ = std::chrono::steady_clock::now();
};

}  // namespace

namespace mcla::gpu {

// ---------------------------------------------------------------------------
// Renderer
// ---------------------------------------------------------------------------

Renderer::~Renderer() {
  Shutdown();
}

bool Renderer::Initialize(const rex::NativeWindow& window, const Options& options,
                          std::shared_ptr<OverlayChannel> overlay_channel,
                          std::shared_ptr<OverlayHost> overlay_host) {
  if (initialized_) {
    return true;
  }
  if (!overlay_channel || !overlay_host) {
    REXLOG_ERROR("[gpu] renderer: no overlay channel/host; the SDK overlays could not be drawn");
    return false;
  }
  plume::RenderWindow render_window{};
  if (!GetRenderWindow(window, render_window)) {
    return false;
  }
  overlay_host_ = std::move(overlay_host);
  SwapChain::Options swap_options = options.swap_chain;
  sdr_transport_image_failed_ = false;
  // Each step needs the ones before it; on a failure everything already made
  // is torn down in reverse (each Shutdown is a no-op on a component that was
  // never initialized).
  bool ok = device_.Initialize(options.device) && frames_.Initialize(device_) &&
            heap_.Initialize(device_, frames_) && guest_layout_.Initialize(device_, heap_) &&
            shaders_.Initialize(device_);
  if (ok) {
#if defined(_WIN32)
    const bool vulkan = ActiveBackend() == Backend::kVulkan;
    const auto adapter = vulkan && device_.device() ? backend::QueryAdapterIds(device_.device())
                                                    : backend::AdapterIds{};
    may_use_composed_copy_ = render_wait::MayUseComposedCopy(true, vulkan, adapter.vendor_id);
#endif
    hdr::Start(render_window, WantsSdrTransport());
    swap_options.output = hdr::Wanted();
    // A pack that is in place is attached now, as before the store could start without one;
    // with none the store stays pending until AttachShaderPacks (the packs are built from the
    // player's game files after the renderer, which draws the ISO wizard, is up). Until then a
    // guest draw is skipped (Scene: kVsNotInPack, counted by the store too).
    // Scene::CountSkip logs the first four draws skipped for want of a pack as errors, then counts
    // them; the app attaches the packs before the guest starts, so none are skipped in its flow.
    // The app may hold the attach back: packs whose stamp is stale are rebuilt first, and a pack
    // that is mapped here could not be replaced.
    if (!g_shader_pack_gate || g_shader_pack_gate()) {
      const hitch::WorkerScope attach(hitch::Work::kShaderPack);
      shaders_.AttachFirst(ShaderStore::SearchFolders(g_shader_pack_folder));
    } else {
      REXLOG_INFO("[gpu] shader pack: not attached at startup; the app checks and, where needed, "
                  "rebuilds it first");
    }
    samplers_.Initialize(device_, heap_);
    pipelines_.Initialize(device_, guest_layout_, shaders_);
    if (shaders_.attached()) {
      OnShaderPackAttached();
    }
    ok = upload_.Initialize(device_) &&
         geometry_.Initialize(device_, frames_, upload_, guest_memory_) &&
         // Before the EDRAM: the window's size can pick the render scale.
         swap_chain_.Initialize(device_, render_window, swap_options);
  }
  if (ok) {
    hdr::SetActive(swap_options.output, swap_chain_.output());
    present_output_ = swap_chain_.output();
    // The window's size: the swap chain's; a window with no area yet has none,
    // then what the window reports; with neither it measures as the game's
    // screen (1x).
    uint32_t width = swap_chain_.width();
    uint32_t height = swap_chain_.height();
    if (width == 0 || height == 0) {
      GetWindowPixelSize(window, width, height);
      if (width == 0 || height == 0) {
        REXLOG_WARN("[gpu] the window has no size yet: a render scale taken from it measures it "
                    "as the game's {}x{}",
                    kAssumedScreenWidth, kAssumedScreenHeight);
      }
    }
    // The picture's frame in the window (ASPECT RATIO): "the screen" the scale measures is its 16:9 area.
    const mc::frame::Rect frame = mc::ultrawide::FrameFor(width, height);
    render_scale_ = ChooseStartRenderScale(frame.w, frame.h, [&](Scale wanted) {
      return device_.AdmitLargeOutput(wanted, width, height);
    });
    PublishWindowSize(width, height);
    edram_.Initialize(device_, frames_, heap_, render_scale_);
    // mcla_gpu_edram_capture: the detector asks for a RenderDoc capture.
    edram_.SetCaptureRequest([this] { capture_.Request(); });
    // mcla_gpu_watch_base: the diagnostic watch, and its capture.
    watch::Configure();
    watch::SetCaptureRequest([this] { capture_.Request(); });
    ok = passes_.Initialize(device_, frames_, heap_, edram_) &&
         resolve_memory_.Initialize(device_, frames_, heap_, upload_, guest_memory_, passes_,
                                    textures_, pass_timing_) &&
         resolve_.Initialize(device_, frames_, heap_, guest_memory_, textures_, edram_, passes_,
                             pass_timing_, resolve_memory_);
  }
  if (ok) {
    // The ambient occlusion lists its pipelines too (ao.h); it never fails the renderer.
    ao_.Initialize(device_, frames_, heap_, passes_, edram_, pass_timing_, resolve_, upload_);
    shafts_.Initialize(passes_, edram_, pass_timing_);  // the sun shafts too (shafts.h)
    clouds_.Initialize(device_, frames_, heap_, passes_, edram_, pass_timing_);  // volumetric clouds (clouds.h)
    volumetrics_.Initialize(device_, frames_, heap_, passes_, edram_, pass_timing_);  // and the volumetric light (volumetrics.h)
    volumetrics_.SetInputSource(&vol_inputs_);  // its street lamps and headlights are the producer's (volumetrics_inputs.h)
#if __has_include("local_shadow.h")
    vol_inputs_.SetLocalShadow(&local_shadow_);  // and the headlights are shadowed by the replay's maps (local_shadow.h)
#endif
    gbuffer_.Initialize(passes_, edram_, pass_timing_);  // and the G-buffer's sidecar (gbuffer.h): made on the first draw that carries it
    screen_.Initialize(device_, heap_, passes_, edram_, pass_timing_);  // and the shared screen products (screen_shared.h): the AO's depth chain published, the Hi-Z, made only while wanted
    screen_.ListChainAtStart(ao_.ChainKindsAtStart());  // Boot precache includes the ambient occlusion depth and colour chain pipelines requested at startup.
    ssr_.Initialize(device_, heap_, passes_, edram_, pass_timing_, &frames_);  // and the screen-space reflections (ssr.h): the layout and the shaders, the pipelines only when the setting is on
    rr_guides_.Initialize(device_, frames_, heap_, passes_, pass_timing_);  // and DLSS Ray Reconstruction's guide pass (rr_guides.h): the layouts and shaders; the pipelines only when it is first wanted
    rr_guides_.SetGBuffer(&gbuffer_);
    car_refl_.Initialize(passes_, edram_, pass_timing_, device_, frames_, heap_);  // and the car self-reflection's history pass (car_selfrefl.h)
    car_dump_.Initialize(device_, frames_, guest_memory_);  // and the debug car dump (car_dump.h)
    car_refl_.SetCarDump(&car_dump_);
    car_frame_.Initialize(guest_memory_);  // and the player car's draws (car_frame.h), which the car effects ask for
    mirror_glass_.Initialize(car_frame_);  // and the side mirrors' glass finder, a listener of the car's draws (mirror_glass.h; debug only, idle while mcla_gpu_mirror_glass is off)
    headlights_.Initialize(guest_memory_);  // and the cars' headlights (headlight_rig.h), which the lit shaders' variant reads
    car_shadow_.Initialize(device_, frames_, heap_, passes_, edram_, pass_timing_);  // and the player car's sun shadow map (car_shadow_map.h)
    car_shadow_.SetCarFrame(&car_frame_);
    car_shadow_.SetAmbientOcclusion(&ao_);  // the world's sun direction
    mirror_view_.Initialize(device_, frames_, heap_, passes_, edram_, pass_timing_);  // and the shared rear view (mirror_view.h): nothing is made until mcla_gpu_mirror_view is on
    mirror_overlay_.Initialize(device_, frames_, heap_, passes_, edram_, pass_timing_);  // and the side mirrors' glass overlay (mirror_overlay.h): its pipelines are listed with the precache where mcla_gpu_mirror_overlay is on
    vehicle_fx_.Initialize(device_, frames_, passes_, edram_, pass_timing_);  // a car's light effects (vehicle_fx_pass.h): nothing more until a car declares one
    // The headlight shadow maps (local_shadow.h): a second pass over the main view's opaque draws from the cars' lamps; makes nothing until a draw is seen.
    local_shadow_.Initialize(device_, frames_, heap_, passes_, edram_, pass_timing_, upload_, shaders_, guest_layout_);
    // The one shadow atlas (shadow_atlas.h): the replay is its first provider and the light manager reads its published form; both use it only with mcla_gpu_light_frame bit 8.
    shadow_atlas_.Initialize(device_, frames_, heap_);
    local_shadow_.SetShadowAtlas(&shadow_atlas_);
    // The street lamps' shadows (lamp_shadows.h): a second provider of the atlas, joined only while mcla_gpu_lamp_shadows is on and the game's lamp list has lamps (by night); the
    // replay draws their passes and the deferred light pass reads their views. Nothing runs with the setting off (the default).
    lamp_shadows_.SetShadowAtlas(&shadow_atlas_);
    local_shadow_.SetLampShadows(&lamp_shadows_);
    light_manager_.SetShadowAtlas(&shadow_atlas_);
    // The passive light manager (light_manager.h): off unless mcla_gpu_lights_census is set; it reads the rig's lights, the replay's maps and the volume's inputs and changes none of them.
    light_manager_.Initialize(upload_, headlights_, local_shadow_);
    // The one picker of the lights (light_pick.h, shared light sources): the rig's four lights and the cars that get shadow views are picked by the manager's picker (mcla_gpu_light_pick).
    headlights_.SetLightPicker(&light_manager_.Pickers());
    local_shadow_.SetLightPicker(&light_manager_.Pickers());
    local_shadow_.SetLightManager(&light_manager_);  // the replay picks from the manager's frame of lights when mcla_gpu_light_frame bit 4 says so
    vol_inputs_.SetLightManager(&light_manager_);
    // The deferred local light pass (local_lights.h): makes nothing until mcla_gpu_local_lights is on; reads the G-buffer's planes, the shared products' camera, the AO's pose and the manager's frame.
    local_lights_.Initialize(device_, frames_, heap_, passes_, edram_, pass_timing_);
    local_lights_.SetGBuffer(&gbuffer_);
    local_lights_.SetScreenShared(&screen_);
    local_lights_.SetAmbientOcclusion(&ao_);
    local_lights_.SetLightManager(&light_manager_);
    local_lights_.SetLampShadows(&lamp_shadows_);
    // The probe field's apply (gi_apply.h): makes nothing until a probe field runs (SetGiField: the integration, gives it); reads the G-buffer's RT1 and RT2, the shared products' depth
    // and camera, and the AO's visibility, light and pose. The AO asks it for the screen-space bounce light's share (SetGiApply).
    gi_apply_.Initialize(device_, frames_, heap_, passes_, edram_, pass_timing_);
    gi_apply_.SetGBuffer(&gbuffer_);
    gi_apply_.SetScreenShared(&screen_);
    gi_apply_.SetAmbientOcclusion(&ao_);
    gi_apply_.SetCarFrame(&car_frame_);  // the player's box, for the cabin term (gi_cabin_rules.h)
    ao_.SetGiApply(&gi_apply_);
    // The probe field (gi_field.h): its layouts and shaders now, its pipelines listed with the precache below when the setting is not off at the start, its textures made when a frame
    // first wants them. The integration (gi_integration.h) gives it the setting and the frame (its city scene is set below, with the city block); the apply reads it.
    gi_field_.Initialize(device_, frames_, heap_, passes_, pass_timing_, gi_setting::Current().level != gi::Level::kOff);
    gi_apply_.SetGiField(&gi_field_);
    // The player's car as ray tracing structures (car_rt_scene.h), where the device can trace rays inline; it builds nothing until an effect
    // asks for it. Initialized before the effects that use it (the ray traced car reflections).
    {
      const bool vulkan = ActiveBackend() == Backend::kVulkan;
      const std::string why = ActiveBackend() == Backend::kMetal ? "Metal ray tracing is not implemented" :
                              CarRtUnsupportedReason(device_.capabilities(), vulkan, device_.wave_ops());
      if (!why.empty()) {
        REXLOG_INFO("[gpu] car ray tracing: not available: {}", why);
      } else if (car_rt_.Initialize(device_, frames_, upload_, heap_, passes_, edram_, pass_timing_, car_frame_)) {
        if (gpu_class::CurrentRtTier() == gpu_class::RtTier::kNone) {
          // The device can trace, but the ray tracing tier (rt_tier.h) is none: a card with no ray tracing units (the GTX 10 and 16 series run DXR in the
          // shaders, far too slowly) or the Low class (shared memory). The effects stay off and the pause row does not offer RAY TRACED (CarRtReflAvailable);
          // the structures are still set up, so mcla_gpu_rt_tier can force a tier for a test. The launcher reads this line like the others.
          REXLOG_INFO("[gpu] car ray tracing: not available: the ray tracing tier is none on this graphics card or class (see the '[gpu] ray tracing tier' line), "
                      "so the ray traced car effects stay off");
        } else if (vulkan) {
          REXLOG_INFO("[gpu] car ray tracing: available (Vulkan ray queries, VK_KHR_ray_query): the player's car is built into ray tracing "
                      "structures while an effect asks for them");
        } else {
          REXLOG_INFO("[gpu] car ray tracing: available (DirectX Raytracing 1.1, shader model {}.{}): the player's car is built into ray tracing "
                      "structures while an effect asks for them",
                      device_.capabilities().shaderModel >> 4, device_.capabilities().shaderModel & 0xF);
        }
      } else {
        REXLOG_WARN("[gpu] car ray tracing: the device can trace rays but the structures could not be set up: not available");
      }
    }
    // The ray traced half of the self-reflection (car_rt_refl.h): after the car's structures exist (their descriptor set is in its layout)
    // and before the precache starts.
    car_rt_refl_.Initialize(device_, frames_, heap_, passes_, pass_timing_, &car_rt_, car_refl_.ListedAtStart());
    car_refl_.SetCarRtRefl(&car_rt_refl_);
    // And the ray traced occlusion and sun term around the car (ao.h, car_rt_ao.h): the occlusion's own pass, with the same structures.
    ao_.InitializeCarRt(&car_rt_, &car_frame_);
    // === CITY RAY TRACING (city_rt_scene.h, city_rt_shadow.h): the city's geometry (the city pack the launcher builds, in the shader pack folder's `city` folder) as ray tracing
    // structures that join the car scene's top level, and the sun's shadows traced against them, read by the contact march. Both make nothing until the setting asks (mcla_gpu_rt_shadows;
    // auto is the High class), and nothing at all without ray queries.
    {
      city_rt_.Initialize(device_, frames_, upload_, pass_timing_, timing_, CityPackFolder() / larecomp::citypack::kPackFileName, gpu_class::Current());
      if (g_city_pack_hooks.state) {
        // The app decides whether the pack in place is the player's (stat only) and builds it in the background when it is not; without hooks (a build with no app) the pack is opened as it is.
        city_rt_.SetPackProbe(g_city_pack_hooks.state, g_city_pack_hooks.request_build);
      }
      // the city's hit data (the file the hit data's builder writes beside the pack; nothing is made until a consumer wants it) and the scene service that every consumer asks for
      // the top level, the structures and the hit data (rt_scene_service.h).
      city_hit_.Initialize(device_, frames_, upload_, pass_timing_, heap_, CityPackFolder() / larecomp::citypack::kHitFileName, CityPackFolder() / larecomp::citypack::kTexFileName, gpu_class::Current());
      if (g_city_pack_hooks.hit_state) {
        // The app decides whether the hit data in place is the player's (stat only) and builds it in the background when it is not, once a consumer wants it and the pack is open.
        city_hit_.SetFileProbe(g_city_pack_hooks.hit_state, g_city_pack_hooks.request_hit_build);
      }
      city_rt_.SetHitScene(&city_hit_);
      rt_scene_.Initialize(&car_rt_, &city_rt_, &city_hit_);
      ao_.InitializeRtAo(car_rt_, &city_rt_, rt_scene_);
      car_rt_refl_.SetSceneService(&rt_scene_);  // Requests scene geometry, hit data and textures for city reflections on car paint (city_refl.h).
      // Ray tracing world frame (rt_world_frame.h): the world's rows and the lamps of every frame that has a top level, car or no car, in t10 and t11 of the car scene's set (the scene's builder tells it the view and
      // binds the buffers; the scene writes them at the trigger). The AO's draw hook gives it the light, the car frame the sky and the environment map, the shared products the exposure, the pack the lamps.
      {
        RtWorldFrame::Sources world_sources;
        world_sources.ao = &ao_;
        world_sources.cars = &car_frame_;
        world_sources.screen = &screen_;
        world_sources.city = &city_rt_;
        world_sources.service = &rt_scene_;
        world_sources.lights = &light_manager_;  // ray-traced bounce light: the headlights of the frame and the cars' lamps, for the emitters
        rt_world_.Initialize(device_, frames_, world_sources);
        car_rt_.SetWorldFrame(&rt_world_);
      }
      car_rt_.SetCityScene(&city_rt_);
      car_rt_.SetService(&rt_scene_, &city_hit_);
      city_shadow_.Initialize(device_, frames_, heap_, passes_, pass_timing_, &car_rt_, &city_rt_, &rt_scene_, /*listed_at_start=*/true);
      ao_.SetCityRtShadow(&city_shadow_);
      // the screen-space reflections' ray traced fallback (ssr_rt.h): the SSR host pass layout with the output set and this scene's ray tracing set; nothing is made where the device cannot trace.
      ssr_.InitializeRt(device_, frames_, heap_, passes_, pass_timing_, &car_rt_, &rt_scene_, &rt_world_);
      // The probe field integration (gi_integration.h) needs city acceleration structures to determine its safe range and trace probe rays.
      gi_integration_.Initialize(&gi_field_, &gi_apply_, &ao_, &city_rt_);
      // The probe field's update (gi_update.h): the rays of the probes and their blend, in the top level the car scene builds. Its pipelines are listed with the precache when the setting is not off at
      // the start as it will be once the update is built in; given to the integration only where the device can trace and its layouts and shaders exist (else the row says NOT READY and no field is made).
      {
        const bool update_listed = gi_setting::Decide(gpu_class::Known() ? gpu_class::Current() : gpu_class::GpuClass::kLow, gpu_class::CurrentRtTier(), larecomp::settings::mcla_gpu_rt_gi.Get(), true).level !=
                                   gi::Level::kOff;
        gi_update_.Initialize(device_, frames_, heap_, passes_, pass_timing_, gi_field_, car_rt_, city_rt_, city_hit_, rt_scene_, rt_world_, update_listed);
        if (gi_update_.available()) {
          gi_integration_.SetUpdate([this](plume::RenderCommandList* list, uint32_t frame_slot, const gi::GiFrame& update_frame) { gi_update_.Record(list, frame_slot, update_frame); },
                                    [this](gi::Level level) { gi_update_.OnWant(level); });
        }
        // The per-pixel detail pass (gi_pixel.h): the apply runs it, at ULTRA on a strong card only. Its pipelines are made in the background the first time it is wanted; nothing is made now.
        gi_pixel_.Initialize(device_, frames_, heap_, passes_, pass_timing_, gi_field_, car_rt_, city_rt_, city_hit_, rt_world_);
        if (gi_pixel_.available()) {
          gi_apply_.SetGiPixel(&gi_pixel_);
        }
        // Local Light Shadows RT (rt_lights.h): the ray visibility of the top K lights, run by the deferred light pass when explicitly requested (its pipelines are listed with the
        // precache the first time it is wanted).
        rt_lights_.Initialize(device_, frames_, heap_, passes_, pass_timing_, car_rt_, rt_world_, rt_scene_);
        if (rt_lights_.available()) {
          local_lights_.SetRtLights(&rt_lights_);
        }
      }
    }
    // The ray tracing benchmark (rt_bench.h, rt_tier.h): once with a card that can trace (kept next to larecomp.toml), while the GPU is idle and before the
    // precache below starts its builder. The result updates the reported RT tier.
    rt_bench::RunIfWanted(device_);
    // The resolve conversions and the decode listed the pipelines a session
    // uses (host_precache.h): one builder thread makes them while the rest of
    // the renderer starts and the guest boots.
    passes_.precache().Start();
    geometry_.SetResolveMemory(&resolve_memory_);  //
    textures_.Initialize(device_, frames_, heap_, upload_, guest_memory_, resolve_,
                         resolve_memory_);
    vram_.Initialize(device_, textures_, resolve_, resolve_memory_, edram_);
    scene_.Initialize(upload_, pipelines_, samplers_, geometry_, edram_, textures_, resolve_,
                      guest_layout_, heap_, pass_timing_, post_);
    scene_.SetCapturePasses(&passes_);
    title_puddle_capture_.Initialize(device_, frames_, heap_);
    if (title_puddle_capture_.enabled()) scene_.SetTitlePuddleCapture(&title_puddle_capture_);
    // The guest's occlusion queries (the sun's glare): never fails the renderer.
    occlusion_.Initialize(device_);
    scene_.SetOcclusion(&occlusion_);
    scene_.SetTemporal(&temporal_);
    scene_.SetAmbientOcclusion(&ao_);
    ao_.SetCarFrame(&car_frame_);
    ao_.SetCarShadowMap(&car_shadow_);  // the contact shadows read the car shadow map (car_shadow_map.h)
    ao_.SetGBuffer(&gbuffer_);  // the occlusion, the bounce light and the contact shadows ask for the G-buffer's normal plane and read it (ao.h)
    ao_.SetScreenShared(&screen_);  // ... and hand their depth chain to the shared screen products (ao.h, screen_shared.h)
    car_refl_.SetScreenShared(&screen_);  // ... and the car self-reflection reads the frames' cameras and the colour capture from them (car_selfrefl.h)
    scene_.SetSunShafts(&shafts_);
    shafts_.SetClouds(&clouds_);
    scene_.SetClouds(&clouds_);
    scene_.SetVolumetrics(&volumetrics_);
    scene_.SetGBuffer(&gbuffer_);
    scene_.SetScreenShared(&screen_);
    ssr_.SetScreenShared(&screen_);  // the reflections read the Hi-Z, colour_post and the camera of the shared products, the G-buffer's planes and the AO's camera (ssr.h)
    ssr_.SetGBuffer(&gbuffer_);
    ssr_.SetResolveCache(&resolve_);
    ssr_.SetAmbientOcclusion(&ao_);
    scene_.SetScreenReflections(&ssr_);
    scene_.SetCarSelfRefl(&car_refl_);
    scene_.SetCarDump(&car_dump_);
    scene_.SetCarFrame(&car_frame_);
    scene_.SetMirrorGlass(&mirror_glass_);
    scene_.SetHeadlightRig(&headlights_);
    scene_.SetCarShadowMap(&car_shadow_);
    scene_.SetMirrorView(&mirror_view_);
    scene_.SetMirrorOverlay(&mirror_overlay_);
    scene_.SetVehicleFx(&vehicle_fx_);
    scene_.SetLocalShadow(&local_shadow_);
    scene_.SetLightManager(&light_manager_);
    scene_.SetLocalLights(&local_lights_);
    vpl_.Initialize(device_, frames_, heap_, passes_, edram_, pass_timing_, light_manager_,
                    car_rt_, car_frame_, screen_, ao_, gbuffer_, rt_world_, rt_scene_);
    vpl_.Prewarm(Pipelines::StartSampleCounts(device_), plume::RenderFormat::R16G16B16A16_FLOAT);  // the main colour's host format (format.cpp: k_2_10_10_10_FLOAT)
    local_lights_.Prewarm(Pipelines::StartSampleCounts(device_), plume::RenderFormat::R16G16B16A16_FLOAT);
    scene_.SetVirtualBounce(&vpl_);
    scene_.SetGiApply(&gi_apply_);
    scene_.SetGiIntegration(&gi_integration_);
    scene_.SetRtWorldFrame(&rt_world_);
    scene_.SetCarRtScene(&car_rt_);
    car_rt_.SetTextureCache(&textures_);  // the car ray tracing's materials ask it for the textures of the cars beside the player (TextureCache::Peek2D)
    ok = post_.Initialize(device_, heap_, upload_, passes_, edram_, pass_timing_) &&
         present_.Initialize(device_, frames_, heap_, upload_, passes_, textures_, pass_timing_,
                             SwapChain::FormatFor(swap_chain_.hdr()), swap_chain_.hdr()) &&
         overlay_.Initialize(device_, frames_, heap_, upload_, std::move(overlay_channel),
                             SwapChain::FormatFor(swap_chain_.hdr()), swap_chain_.hdr());
    if (ok && !present_.BuildSdrTransport(swap_chain_.output(), swap_chain_.format())) {
      const auto failed_output = swap_chain_.output();
      REXLOG_WARN("[gpu] {}: could not build the transport pass; using SDR",
                  PresentOutputName(failed_output));
      swap_chain_.Shutdown();
      swap_options.output = PresentOutput::kSdr;
      ok = swap_chain_.Initialize(device_, render_window, swap_options);
      if (ok) {
        present_output_ = swap_chain_.output();
        hdr::SwitchDone(failed_output, present_output_);
        PublishWindowSize(swap_chain_.width(), swap_chain_.height());
      }
    }
  }
  if (ok) {
    // The frame's scene and UI as two layers: HDR10 output keeps the UI at paper white with them
    // (frame_layers.h). Not wanted, they make nothing and touch no draw; a failure to make them
    // leaves the HDR output on the front buffer (stage 1), which is not a reason to stop.
    layers_.Request(FrameLayers::kRequesterHdr, swap_chain_.hdr());
    const bool layers_ok = layers_.Initialize(passes_, edram_, pass_timing_);
    scene_.SetFrameLayers(&layers_);  // a draw is touched only while the layers are active
    if (swap_chain_.hdr()) {
      SetUpHdrScene(layers_ok);
    }
  }
  if (ok) {
    flicker_probe_.Initialize(device_, frames_, swap_chain_.sdr_transport()
                                                   ? SwapChain::FormatFor(false)
                                                   : swap_chain_.format());
    capture_readback_.Initialize(device_, frames_, pass_timing_);  // capture mode: made on a take's first frame
    // The temporal groundwork's passes: made on first use, never fail the renderer.
    // The upscaler backend (FidelityFX, when the build has it) is probed on a worker thread.
#if defined(__APPLE__)
    temporal_.SetMetalAutoRefresh(swap_chain_.native() ? swap_chain_.native()->getRefreshRate() : 0);
#endif
    temporal_.Initialize(device_, frames_, passes_, pass_timing_, textures_, resolve_,
                         edram_);
    temporal_.SetRrGuidePass(&rr_guides_);  // the upscale runs the guide pass where Ray Reconstruction (or a guide view) wants it
    temporal_.SetMirrorView(&mirror_view_);
    temporal_.SetCarFrame(&car_frame_);
    // Frame generation: probed on a worker thread; the setting is taken at a frame boundary.
    fg_.Initialize(device_, frames_, passes_, pass_timing_, layers_, temporal_, swap_chain_);
    using VramSetting = vram_warning::Setting;
    // Its images and AMD's context are not something the budget's response can release; its lines
    // name them (vram_budget.h), and frame generation asks the budget's rule before it takes any.
    vram_.AddHolder("frame generation", [this] { return fg_.HeldBytes(); }, VramSetting::kFrameGeneration);
    // The city's hit data pool (64 to 256 MiB) is not something the response can release (the structures built over it would be rebuilt): its line names it.
    vram_.AddHolder("city hit data", [this] { return city_hit_.HeldBytes(); }, VramSetting::kRtCity);
    // The headlight shadow maps' atlas (the replay's own or the shared one: local_shadow.h HeldBytes counts both) is memory the response cannot release either: the lines name it.
    vram_.AddHolder("headlight shadow atlas", [this] { return local_shadow_.HeldBytes(); }, VramSetting::kLightShadows);
    // The probe field's textures (gi_field.h): the OS counts them in the use it reports and the caches' trim cannot give them back; the field asks the room test before it makes any.
    vram_.AddHolder("probe field", [this] { return gi_field_.HeldBytes(); }, VramSetting::kRtBounce);
    vram_.AddHolder("probe update", [this] { return gi_update_.HeldBytes(); }, VramSetting::kRtBounce);
    vram_.AddHolder("per-pixel bounce light", [this] { return gi_pixel_.HeldBytes(); }, VramSetting::kRtBounce);
    vram_.AddHolder("screen targets", [this] {
      return gbuffer_.HeldBytes() + screen_.HeldBytes() + ao_.HeldBytes() + shafts_.HeldBytes() +
             clouds_.HeldBytes() + volumetrics_.HeldBytes() + ssr_.HeldBytes() + gi_apply_.HeldBytes() + vpl_.HeldBytes();
    });
    vram_.AddHolder("vehicle targets", [this] {
      return car_refl_.HeldBytes() + car_shadow_.HeldBytes() + mirror_view_.HeldBytes();
    });
    vram_.AddHolder("ray tracing structures and scratch", [this] {
      return car_rt_.HeldBytes() + city_rt_.HeldBytes() + rt_world_.HeldBytes();
    });
    vram_.AddHolder("display and HDR", [this] {
      return layers_.HeldBytes() + hdr_scene_.HeldBytes() + hdr_tone_.HeldBytes();
    });
    vram_.AddHolder("temporal scaling", [this] { return temporal_.HeldBytes(); }, VramSetting::kUpscaling);
    vram_.AddHolder("DLSS frame generation", [this] { return dlssg_.HeldBytes(); }, VramSetting::kFrameGeneration);
    vram_.AddHolder("upload heaps", [this] { return upload_.HeldBytes(); });
    vram_.AddHolder("ray traced light visibility", [this] { return rt_lights_.HeldBytes(); });
    // DLSS frame generation: asked of Streamline when it has started; the setting is taken at a
    // frame boundary.
    dlssg_.Initialize(device_, frames_, passes_, pass_timing_, layers_, temporal_, present_,
                      swap_chain_);
    const bool pass_timing = larecomp::settings::mcla_gpu_pass_timing.Get();
    //
    timing_.Initialize(device_, pass_timing || larecomp::settings::mcla_gpu_frame_timing.Get());
    pass_timing_.Initialize(device_, pass_timing);
    markers_.Initialize(device_);
    capture_.Initialize();
    census_.SetEnabled(larecomp::settings::mcla_gpu_memory_census.Get());
    validate_ = larecomp::settings::mcla_gpu_validate.Get();
#ifndef NDEBUG
    teardown_diagnostics_ = true;  // Debug Plume builds request the graphics API's validation layer.
#else
    teardown_diagnostics_ = validate_ || options.device.debug_layer ||
        (ActiveBackend() == Backend::kVulkan &&
         (std::getenv("VK_INSTANCE_LAYERS") || std::getenv("VK_LOADER_LAYERS_ENABLE")));
#endif
    batch_draws_ = larecomp::settings::mcla_gpu_batch_draws.Get();
    profile_records_ = larecomp::settings::mcla_gpu_scene_profile.Get();
    if (larecomp::settings::debug_menu.Get() && larecomp::settings::mcla_test_present_nowait.Get()) {
      present_nowait_ = ActiveBackend() == Backend::kD3D12;
      REXLOG_INFO("[gpu] present nowait test: {}", present_nowait_ ? "enabled on D3D12" : "D3D12 only");
    }
    release_early_ = larecomp::settings::mcla_gpu_present_release.Get();
    // The swap chain exists and the render thread, which marks the frames, has not started.
    latency::Initialize(device_, swap_chain_);
    check_release_ = release_early_ && larecomp::settings::mcla_gpu_present_release_check.Get();
#if defined(_WIN32)
    UpdateComposedPresentCeiling();
#endif
    ok = thread_.Start(*this, kIdlePeriod);
  }
  if (!ok) {
    latency::Shutdown();
    capture_.Shutdown();
    occlusion_.Shutdown();
    pass_timing_.Shutdown();
    timing_.Shutdown();
    fg_.Shutdown();
    dlssg_.Shutdown(swap_chain_);
    temporal_.Shutdown();
    rt_lights_.Shutdown();  // Shut down ray-traced light visibility before the car scene, world frame and scene service that it references.
    gi_pixel_.Shutdown();  // Shut down the detail pass before its probe field, scenes, world frame and lights.
    rr_guides_.Shutdown();  // it holds a pointer to the G-buffer: before it
    ssr_.Shutdown();  // it holds pointers to the AO, the shared products and the G-buffer: before them
    rt_world_.Shutdown();  // it holds pointers to the AO, the car frame, the shared products and the city scene (and asked the AO's draw hook for the light): before them
    gi_integration_.Shutdown();  // it holds pointers to the field, the apply, the AO and the city scene: first
    gi_update_.Shutdown();  // it holds pointers to the field, the car scene, the city scene, the scene service and the world frame: before the field (and before HostPasses)
    vpl_.Shutdown();
    gi_apply_.Shutdown();  // the same: before the AO, the shared products and the G-buffer it reads (the AO holds a pointer to it: after the AO's last frame, which is over)
    gi_field_.Shutdown();  // after the apply that reads it, GPU idle and the FrameRing drained, before HostPasses shuts down
    local_lights_.Shutdown();  // before the owners it reads (the AO, the shared products, the G-buffer, the manager)
    ao_.Shutdown();
    screen_.Shutdown();  // the AO holds a pointer to it: after the AO
    shafts_.Shutdown();
    clouds_.Shutdown();
    volumetrics_.Shutdown();  // before the headlight shadow maps it reads (volumetrics_inputs.h)
    light_manager_.Shutdown();  // after the volume, whose inputs it looks at
    lamp_shadows_.Reset();  // leaves the shadow atlas and the game's lamp list's hook before the replay (its owner) and the atlas go
    local_shadow_.Shutdown();
    shadow_atlas_.Shutdown();  // after the replay, its provider
    gbuffer_.Shutdown();
    vehicle_fx_.Shutdown();
    mirror_overlay_.Shutdown();
    mirror_view_.Shutdown();
    car_shadow_.Shutdown();
    car_refl_.Shutdown();
    car_dump_.Shutdown();
    city_shadow_.Shutdown();  // before the car scene it traces against and the pipelines' owner
    rt_scene_.Shutdown();
    city_rt_.Shutdown();
    city_hit_.Shutdown();  // after the structures that evicted their blocks from it
    car_rt_refl_.Shutdown();
    car_rt_.Shutdown();
    mirror_glass_.Shutdown();
    car_frame_.Shutdown();
    headlights_.Shutdown();
    flicker_probe_.Shutdown();
    capture_readback_.Shutdown();
    hdr_tone_.Shutdown();
    hdr_scene_.Shutdown();
    layers_.Shutdown();
    overlay_.Shutdown();
    present_.Shutdown();
    post_.Shutdown();
    vram_.Shutdown();
    textures_.Shutdown();
    resolve_.Shutdown();
    resolve_memory_.Shutdown();
    scene_.ReleaseToneCapture();
    passes_.Shutdown();
    edram_.Shutdown();
    swap_chain_.Shutdown();
    fg_.ReleaseQueue();
    hdr::Stop();
    geometry_.Shutdown();
    upload_.Shutdown();
    pipelines_.Shutdown();
    samplers_.Shutdown();
    shaders_.Shutdown();
    guest_layout_.Shutdown();
    heap_.Shutdown();
    frames_.Shutdown();
    rt_bench::Release();
    device_.Shutdown();
    overlay_host_.reset();
    return false;
  }
  initialized_ = true;
  device_.CompleteGameStartup();
  REXLOG_INFO("[gpu] renderer up: {} frames in flight, render thread running (idle tick {} ms), "
              "validator {}, {}, present release {}",
              kFramesInFlight, kIdlePeriod.count(), validate_ ? "on" : "off",
              batch_draws_ ? "a batch every " + std::to_string(batch_draws_) + " draws"
                           : std::string("one submission per guest frame"),
              release_early_ ? (check_release_ ? "early, checked" : "early") : "after the present");
  // The adapters were probed before the device was made: say what the driver left mapped (an ordinary thread, not the loader's).
  if (const std::string helper = larecomp::driver_pin::Describe(); !helper.empty()) {
    REXLOG_INFO("[gpu] {}", helper);
  }
  return true;
}

bool Renderer::SetUpHdrScene(bool layers_ok) {
  if (layers_ok &&
      (hdr_scene_.ready() || hdr_scene_.Initialize(passes_, layers_, pass_timing_))) {
    present_.SetHdrScene(&hdr_scene_);
    // Stage 3, the scene above paper white. Without the variants the scene stays at paper white.
    if (hdr_tone_.ready() ||
        hdr_tone_.Initialize(passes_, shaders_, layers_, post_, pass_timing_)) {
      layers_.SetSceneSource(&hdr_tone_);
      hdr_scene_.SetSceneSource(&hdr_tone_);
      scene_.SetHdrToneMap(&hdr_tone_);
    }
    return true;
  }
  REXLOG_ERROR("[gpu] hdr: the UI layer split could not be set up; the HDR output shows "
               "the front buffer as it is (the scene and the UI together)");
  layers_.Request(FrameLayers::kRequesterHdr, false);
  return false;
}

void Renderer::LoadShaderVariants() {
  if (!shaders_.attached() || shaders_.has_variants()) {
    return;
  }
  const hitch::WorkerScope load(hitch::Work::kShaderPack);
  std::string why;
  if (!shaders_.LoadVariants(&why)) {
    REXLOG_INFO("[gpu] shader variants: the variant pack beside the main shader pack is not available "
                "({}); the HDR output keeps the scene at paper white (stage 2) and the bloom keeps the "
                "game's taps above a render scale of 1x",
                why);
  }
}

void Renderer::OnShaderPackAttached() {
  // The shader variants (shaders.h: the HDR scene's tone map for stage 3, hdr_tonemap.h, and the bloom's
  // Gaussians at a render scale), from the folder the main pack came from. Always, whether HDR output is
  // on or not: the bloom's are used by every start. Before the pipeline records are read: a record that
  // names a variant is dropped while the variants are not loaded. They change the entries (variants,
  // hdr_variant), so this is the one place they are loaded, for a pack attached at startup and for one
  // attached later; HdrToneMap::active() waits for them.
  LoadShaderVariants();
  pipelines_.StartPersistence(shaders_);
}

bool Renderer::AttachShaderPacks(const std::filesystem::path& folder) {
  if (shaders_.attached()) {
    return true;
  }
  if (!initialized_) {
    REXLOG_ERROR("[gpu] shader pack: cannot attach, the renderer is not running");
    return false;
  }
  {
    const hitch::WorkerScope attach(hitch::Work::kShaderPack);
    if (!shaders_.Attach(ShaderStore::BuildFolder(folder))) {
      return false;
    }
  }
  OnShaderPackAttached();
  return true;
}

void Renderer::BeginShutdown() {
  shutting_down_.store(true, std::memory_order_release);
}

void Renderer::AbandonShutdownFrame() {
  // Close the unsubmitted list while all the objects it names are still alive.
  if (frames_.is_open()) {
    scene_.EndFrame(nullptr);
    frames_.Abandon();
    markers_.Drop();
  }
}

void Renderer::OnRenderThreadExit() {
  if (!temporal_.HasXeSSBackend() || !fg_.StopPacer()) return;
  AbandonShutdownFrame();
  frames_.WaitIdle();
  temporal_.ShutdownXeSSOnRenderThread();
}

bool Renderer::Shutdown(bool fast_exit) {
  BeginShutdown();
  if (!initialized_) {
    return false;
  }
  latency::StopXellFrames();
  initialized_ = false;
  ShutdownClock clock;
  // 1. No more recording: the render thread finishes the command it is on and
  //    exits; producers and waiters are released. A thread that does not exit
  //    in time may still be inside any component, so nothing is destroyed.
  clock.Stage("the render thread's stop");
  if (RetainRendererOnStopTimeout(thread_.Stop(kStopDeadline),
                                  [this] { device_.CheckLost("render thread stop"); })) {
    // A render thread still inside acquire or present may own the swap chain
    // and the latency reducer. Keep them together through process exit.
    REXLOG_ERROR("[gpu] renderer left alive after {} presents: its render thread is stuck",
                 presented_);
    clock.Done();  // nothing more happens here: the close watchdog is not to wait for this shutdown
    return true;
  }
#if defined(LARECOMP_GPU_HAS_METAL)
  metal_log_contract::LogSessionTotal(larecomp::settings::mcla_gpu_metal_frame_log.Get(),
                                      metal_session_total_logged_, [&] {
    const auto total = metal_compile_counts::session.Read();
    REXLOG_INFO("[gpu] Metal session shader={} graphics_pipeline={} compute_pipeline={}",
                total[0], total[1], total[2]);
  });
#endif
  const auto plan_teardown = [this, fast_exit](const char* checkpoint) {
    return PlanDeviceTeardown(device_.CheckLost(checkpoint),
                              larecomp::settings::mcla_skip_gpu_teardown.Get(), fast_exit,
                              teardown_diagnostics_);
  };
  const auto stop_cpu_workers = [this, &clock] {
    clock.Stage("stopping city and texture streaming and the display poller");
    city_rt_.StopWorker();
    city_hit_.StopTextureWorker();
    textures_.StopDecodeWorkers();
    hdr::Stop();
  };
  const auto retained_stop = ffx_fg::WaitLimit(ffx_fg::PacerWait::kRetainedStop);
  const bool vulkan = ActiveBackend() == Backend::kVulkan;
  env_hold::g_ready_renderer.store(0, std::memory_order_release);
  env_hold::g_brightness.store(-1.0f, std::memory_order_relaxed);
  // Close admission before touching the pacer, draining queues or releasing
  // objects. An admitted worker can be inside the driver for seconds.
  clock.Stage("stopping new pipeline and vendor work");
  const uint32_t builds = device_.StopPipelineBuilds();
  passes_.precache().StopTakingWork();
  pipelines_.RequestPrecacheStop();
  const bool autosaving = pipelines_.Autosaving();
  const bool lost = device_.CheckLost("renderer shutdown");
  const bool retain = RetainRendererAtExit(lost, builds, autosaving);
  const auto finish_retained = [&](bool lost_at_exit, bool pacer_stopped) {
    // A live worker may still own a command list, fence, cache or context.
    // The process-lifetime renderer keeps the device and these owners together.
    if (lost_at_exit) {
      REXLOG_INFO("[gpu] shutdown: retaining the lost device and {} admitted build(s) for process exit "
                  "(cache autosave {})", builds, autosaving ? "active" : "idle");
    } else {
      clock.Stage("saving the guest pipeline records for process exit");
      const size_t host = passes_.precache().StopForProcessExit();
      const size_t guest = pipelines_.StopForProcessExit();
      REXLOG_INFO("[gpu] shutdown: retaining the renderer for process exit, {} admitted build(s), "
                  "cache autosave {}, pacer {}, {} host, {} guest/cache, {} present, {} post "
                  "and {} vendor worker handle(s)",
                  builds, autosaving ? "active" : "idle", pacer_stopped ? "stopped" : "retained",
                  host, guest, uint32_t(present_.HasBuildWorker()), uint32_t(post_.HasBuildWorker()),
                  device_.vendor_workers());
    }
    stop_cpu_workers();
    const bool interposed = vulkan && dlss::VulkanInstanceProcAddr();
    const auto window = PlanRetainedWindowTeardown(lost_at_exit, pacer_stopped, vulkan, interposed);
    if (window.detach_latency) {
      clock.Stage("detaching window latency for retained shutdown");
      const bool latency_detached = latency::Shutdown(latency::ShutdownMode::kRetainedWindow);
      if (latency_detached) REXLOG_INFO("[gpu] shutdown: detached window latency for retained exit");
      // Vulkan's surface needs the native window (and on Wayland its
      // connection) until destruction. DXGI has no such surface dependency,
      // so retain its chain and any Streamline proxy with the device.
      bool queues_drained = !window.drain_queues;
#if defined(LARECOMP_GPU_HAS_VULKAN)
      if (window.drain_queues && latency_detached && swap_chain_.native()) {
        clock.Stage("draining the Vulkan window queues for retained shutdown");
        queues_drained = backend::vulkan::DrainRetainedWindowQueues(
            device_.queue(), swap_chain_.native(), ffx_fg::WaitLimit(ffx_fg::PacerWait::kDrainFence));
      }
#endif
      if (window.CanReleaseSwapChain(latency_detached, queues_drained) && swap_chain_.native()) {
        clock.Stage("releasing the Vulkan swap chain and surface for retained shutdown", true);
        swap_chain_.Shutdown();
        REXLOG_INFO("[gpu] shutdown: released the Vulkan swap chain and surface before window teardown");
      } else if (vulkan && swap_chain_.native()) {
        // An in-flight latency call can still name the chain. A Streamline
        // interposer can also enter vendor teardown while a worker is inside it.
        // A queue that did not drain can still be presenting a submitted image.
        const char* reason = interposed ? "Streamline interposer owns the chain"
                             : !latency_detached ? "latency call still uses the chain"
                                                 : "presentation queues did not drain";
        REXLOG_INFO("[gpu] shutdown: retaining the Vulkan swap chain for process exit ({})", reason);
      }
    } else if ((lost_at_exit || vulkan) && swap_chain_.native()) {
      REXLOG_INFO("[gpu] shutdown: retaining the swap chain and latency for the running pacer");
    }
    clock.Done();
    REXLOG_INFO("[gpu] renderer shut down after {} presents ({} guest, {} idle, {} skipped)",
                presented_, guest_presents_, idle_presents_, skipped_);
    return true;
  };
  const auto retain_if_lost = [&](const char* checkpoint) {
    if (!device_.CheckLost(checkpoint)) return false;
    fg_.AbandonPacer();
    return finish_retained(true, true);
  };
  const auto join_if_alive = [&](const char* stage, auto join) {
    clock.Stage(stage);
    return JoinUnlessDeviceLost(stage, retain_if_lost, join);
  };
  // The pacer drains what it holds and ends before anything waits the GPU idle or goes.
  clock.Stage("the frame generation pacer's stop");
  const bool stop_pacer = !retain || (vulkan && !lost);
  const bool pacer_stopped = stop_pacer &&
      fg_.StopPacer(retain ? retained_stop : ffx_fg::WaitLimit(ffx_fg::PacerWait::kStop));
  if (!pacer_stopped) fg_.AbandonPacer();
  clock.Stage("the final reports");
  ReportDroppedPresents(present_drops_.TakePending());
  if (release_early_) {
    REXLOG_INFO("[gpu] present release: {} of {} guest presents released the guest early{}",
                early_releases_, guest_presents_,
                check_release_ ? std::format("; {} reads or writes of guest memory after the "
                                             "release (must be 0)",
                                             released_accesses_)
                               : std::string());
  }
  // The last reports (and the validator's CSVs), now that no record arrives.
  if (validate_) {
    validator_.Finish();
  }
  scene_.Finish();
  temporal_.Finish();
  census_.Finish();
  trace_.Finish();
  // Nothing reads or watches guest memory any more.
  guest_memory_.Shutdown();
  if (retain || !pacer_stopped) {
    const bool lost_at_exit = lost || device_.CheckLost("after stopping the frame generation pacer");
    // Leave time for the pacer's fence wait to return and for the pacer to
    // park afterwards. An earlier stop already spent its budget.
    const bool stopped = pacer_stopped ||
        (lost_at_exit && fg_.WaitForAbandonedPacer(stop_pacer ? std::chrono::seconds{0} : retained_stop));
    return finish_retained(lost_at_exit, stopped);
  }
  if (retain_if_lost("renderer shutdown")) return true;
  // A frame held to its time is not presented any more: presenting from here
  // could wait on the window this thread is closing.
  deferred_ = {};
  AbandonShutdownFrame();
  // 2. Drain. Every retirement is released here, release actions included,
  //    while all the components they name are still alive. Skipped by
  //    FrameRing when the device is lost.
  clock.Stage("the first idle wait");
  frames_.WaitIdle();
  if (retain_if_lost("after the first idle wait")) return true;
  if (swap_chain_.using_xess_proxy()) {
    swap_chain_.ReleaseNativeChain();
    if (retain_if_lost("after XeSS proxy shutdown")) return true;
  }
  latency::ReleaseXell();
  for (uint32_t slot = 0; slot < kFramesInFlight; ++slot) ReadCityTiming(slot);
  // 3. Reverse creation order; the GPU is idle, so components destroy their
  //    objects directly. Ordered teardown rather than reblue's deliberate leak:
  //    every Plume object here has a single owner destroyed before the device.
  clock.Stage("the captures and timers");
  capture_.Shutdown();
  title_puddle_capture_.Shutdown();
  gi_pixel_.FinishCapture();
  occlusion_.Shutdown();
  pass_timing_.Shutdown();
  timing_.Shutdown();
  if (retain_if_lost("before vendor shutdown")) return true;
  clock.Stage("the vendor calls and frame generation");
  latency::Shutdown();  // the vendor's calls name the swap chain
  if (retain_if_lost("after latency shutdown")) return true;
  fg_.Shutdown();
  // Release the proxy swap chain before shutting down Streamline. The process-exit
  // branch above leaves both alive, with the render thread and pacer already stopped.
  clock.Stage("DLSS frame generation and the upscaler (Streamline)");
  if (retain_if_lost("before Streamline shutdown")) return true;
  dlssg_.Shutdown(swap_chain_);
  if (retain_if_lost("after DLSS frame generation shutdown")) return true;
  temporal_.Shutdown();
  if (!join_if_alive("joining the host pipeline builders", [this] { passes_.precache().Stop(); })) {
    return true;
  }
  clock.Stage("the effects, the targets and the memory");
  rt_lights_.Shutdown();  // the same, local light ray tracing (rt_lights.h)
  gi_pixel_.Shutdown();  // The detail pass consumes the same frame data (gi_pixel.h).
  rr_guides_.Shutdown();  // it holds a pointer to the G-buffer: before it
  ssr_.Shutdown();  // it holds pointers to the AO, the shared products and the G-buffer: before them
  rt_world_.Shutdown();  // stop the world frame before its dependencies (rt_world_frame.h)
  gi_integration_.Shutdown();  // it holds pointers to the field, the apply, the AO and the city scene: first
  gi_update_.Shutdown();  // it holds pointers to the field, the car scene, the city scene, the scene service and the world frame: before the field (and before HostPasses)
  vpl_.Shutdown();
  gi_apply_.Shutdown();  // the same: before the AO, the shared products and the G-buffer it reads (the AO holds a pointer to it: after the AO's last frame, which is over)
  gi_field_.Shutdown();  // after the apply that reads it, GPU idle and the FrameRing drained, before HostPasses shuts down
  local_lights_.Shutdown();  // before the owners it reads (the AO, the shared products, the G-buffer, the manager)
  ao_.Shutdown();
  screen_.Shutdown();  // the AO holds a pointer to it: after the AO
  shafts_.Shutdown();
  clouds_.Shutdown();  // after the sun shafts, which hold a pointer to it; before the heap and the frame ring it releases into
  volumetrics_.Shutdown();  // before the headlight shadow maps it reads (volumetrics_inputs.h)
  light_manager_.Shutdown();  // after the volume, whose inputs it looks at
  lamp_shadows_.Reset();  // leaves the shadow atlas and the game's lamp list's hook before the replay (its owner) and the atlas go
  local_shadow_.Shutdown();
  shadow_atlas_.Shutdown();  // after the replay, its provider
  gbuffer_.Shutdown();
  vehicle_fx_.Shutdown();
  mirror_overlay_.Shutdown();
  mirror_view_.Shutdown();
  car_shadow_.Shutdown();
  car_refl_.Shutdown();
  car_dump_.Shutdown();
  city_shadow_.Shutdown();
  rt_scene_.Shutdown();
  city_rt_.Shutdown();
  city_hit_.Shutdown();
  car_rt_refl_.Shutdown();
  car_rt_.Shutdown();
  mirror_glass_.Shutdown();
  car_frame_.Shutdown();
  headlights_.Shutdown();
  flicker_probe_.Shutdown();
  capture_readback_.Shutdown();
  hdr_tone_.Shutdown();
  hdr_scene_.Shutdown();
  xess_inputs_.Release(passes_, frames_);
  layers_.Shutdown();
  overlay_.Shutdown();
  if (!join_if_alive("joining the present pipeline builder", [this] { present_.Shutdown(); })) return true;
  if (!join_if_alive("joining the post pipeline builder", [this] { post_.Shutdown(); })) return true;
  passes_.ReleaseImage(sdr_transport_image_);
  clock.Stage("the texture and resolve memory");
  vram_.Shutdown();
  textures_.Shutdown();
  resolve_.Shutdown();
  resolve_memory_.Shutdown();
  clock.Stage("the host passes");
  scene_.ReleaseToneCapture();
  passes_.Shutdown();
  clock.Stage("the swap chain");
  edram_.Shutdown();
  swap_chain_.Shutdown();
  clock.Stage("the display and guest upload caches");
  fg_.ReleaseQueue();  // the swap chain made on it is gone
  hdr::Stop();
  geometry_.Shutdown();
  upload_.Shutdown();
  if (!join_if_alive("joining the guest pipeline builders and saving the cache",
                      [this] { pipelines_.Shutdown(); })) return true;
  clock.Stage("the samplers, the shaders and the guest layout");
  samplers_.Shutdown();
  shaders_.Shutdown();
  guest_layout_.Shutdown();
  const DeviceTeardown final_plan = plan_teardown("final teardown");
  if (final_plan == DeviceTeardown::kRetainLostDevice) {
    return retain_if_lost("final teardown");
  }
  if (final_plan == DeviceTeardown::kLeaveFinalObjects) {
    // The process-lifetime renderer still owns the frames, pending GPU retirements, heap and
    // device. Leave them together for OS cleanup after the SDK shutdown and exit flushes.
    // CHECK: exit status, saved data and close time with three games sharing the GPU on both APIs.
    REXLOG_INFO("[gpu] shutdown: leaving the final GPU objects for process exit (mcla_skip_gpu_teardown)");
  } else {
    // 4. A component shut down above can still retire a release, such as a bindless slot its
    //    images held (DLSS frame generation's, while it was generating). The release writes the
    //    heap, so it runs here, before the heap goes; the GPU is idle, so nothing is waited for.
    clock.Stage("the second idle wait");
    frames_.WaitIdle();
    if (retain_if_lost("after the second idle wait")) return true;
    clock.Stage("the bindless heap and the frames");
    heap_.Shutdown();
    frames_.Shutdown();
    // The last stage is the driver's own: Device::Shutdown names its parts (the queue, the device with its memory allocator, the
    // instance), each one call into the driver that returns by itself. It is where 1.4 to 4.7 s went in the slow closes of 11-20 to 11-22,
    // with another game running (close_watchdog.h), so the close watchdog gives these calls more time than a stage of ours.
    clock.Stage("the device (the driver's own teardown)", true);
    rt_bench::Release();
    device_.Shutdown([&clock](const char* part) { clock.Stage(part, true); });
    REXLOG_INFO("[gpu] shutdown: full GPU teardown complete");
  }
  clock.Done();
  overlay_host_.reset();
  REXLOG_INFO("[gpu] renderer shut down after {} presents ({} guest, {} idle, {} skipped)",
              presented_, guest_presents_, idle_presents_, skipped_);
  return false;
}

void Renderer::Execute(const RecordHeader& header, const uint8_t* payload) {
  if ((hud_map_owner_ || header.type == RecordType::kComposite || header.type == RecordType::kPresent) &&
      HandleHudMapRecord(header, payload)) return;
  ExecuteProfiledRecord(header, payload);
}

void Renderer::ExecuteProfiledRecord(const RecordHeader& header, const uint8_t* payload,
                                     MapRecord map_record) {
  if (!profile_records_) {
    ExecuteRecord(header, payload, map_record);
    return;
  }
  // The record's CPU time: its time less the GPU waits inside it (the totals only grow, so a Take inside the record is harmless).
  ThreadLoad& load = CurrentThreadLoad();
  const uint64_t start = cycles::Now();
  const uint64_t gpu_wait_start = load.gpu_wait_total();
  ExecuteRecord(header, payload, map_record);
  const uint64_t elapsed = cycles::Now() - start;
  const uint64_t waited = load.gpu_wait_total() - gpu_wait_start;
  load.AddRecord(uint32_t(header.type), elapsed - std::min(elapsed, waited));
}

namespace {

bool RadarColor(const RegisterWindow& window, uint32_t color, uint32_t size_bits) {
  rex::xenos::reg::RB_SURFACE_INFO surface;
  surface.value = window.Register(guest::reg::kRbSurfaceInfo);
  rex::xenos::reg::RB_COLOR_INFO info;
  info.value = color;
  const EdramKey key{.base_tiles = uint16_t(info.color_base | (info.color_base_bit_11 << 11)),
                     .pitch = uint16_t(surface.surface_pitch),
                     .format = uint8_t(info.color_format),
                     .samples = uint8_t(MsaaSampleCount(surface.msaa_samples))};
  return ui_map_views::RadarTarget(key, size_bits);
}

bool RadarDraw(const uint8_t* payload) {
  const DrawView view(payload);
  const DrawRecord& record = view.record();
  if (!record.surfaces[0] || record.surfaces[1] || record.surfaces[2] ||
      record.surfaces[3] || record.surfaces[4]) return false;
  const RegisterWindow window = view.registers();
  return RadarColor(window, window.Register(guest::reg::kRbColorInfo), record.target_size_bits);
}

bool RadarClear(const ClearRecord& record) {
  if (record.clear_flags != 1u || (record.flags & kEventSurfaceUnreadable)) return false;
  const RegisterWindow pre(record.state.pre, guest::kEventWindowBegin, guest::kEventWindowBytes);
  if (!pre.DeviceDword(guest::kDevColorSurfaces)) return false;
  const auto* rt0 = record.state.surfaces[0];
  return RadarColor(pre, LoadBe32(rt0 + 0x1C), LoadBe32(rt0 + guest::kSurfaceSizeBitsOffset));
}

}  // namespace

void Renderer::FlushHudMapRecords(MapRecord map_record) {
  size_t offset = 0;
  while (offset < hud_map_records_.size()) {
    RecordHeader header;
    const uint8_t* record = hud_map_records_.data() + offset;
    std::memcpy(&header, record, sizeof(header));
    ExecuteProfiledRecord(header, record + sizeof(header), map_record);
    offset += header.size;
  }
  hud_map_records_.clear();
  hud_map_buffering_ = false;
  hud_map_has_draw_ = false;
}

bool Renderer::HandleHudMapRecord(const RecordHeader& header, const uint8_t* payload) {
  if (header.type == RecordType::kComposite) {
    const auto& marker = *reinterpret_cast<const CompositeRecord*>(payload);
    if (marker.bucket == hud_map_hold::kBegin) {
      FlushHudMapRecords(MapRecord::kDeferred);
      hud_map_owner_ = marker.tag;
      hud_map_sample_.reset();
      if (!hud_map_owner_) hud_map_written_ = 0;
      hud_map_buffering_ = hud_map_written_ && hud_map_owner_ == hud_map_capture_.owner && !edram_.aliasing();
      return false;
    }
    if (marker.bucket == hud_map_hold::kSample) {
      if (hud_map_owner_ && header.size >= sizeof(RecordHeader) + sizeof(hud_map_hold::SampleRecord)) {
        const auto& sample = reinterpret_cast<const hud_map_hold::SampleRecord*>(payload)->sample;
        if (sample.owner == hud_map_owner_) hud_map_sample_ = sample;
      }
      return false;
    }
    if (marker.bucket == hud_map_hold::kEnd) {
      FlushHudMapRecords(MapRecord::kDeferred);
      hud_map_owner_ = 0;
      hud_map_sample_.reset();
      return false;
    }
  }

  if (header.type == RecordType::kResolve && hud_map_sample_) {
    auto sample = *hud_map_sample_;
    hud_map_sample_.reset();
    sample.cut |= scene_.AnchorCut();
    const auto& record = *reinterpret_cast<const ResolveRecord*>(payload);
    const auto copy = ResolveCache::DescribeHudMapCopy(record);
    // CHECK: use the HUD radar timing and held-product read counts on both APIs.
    const bool can_hold = hud_map_buffering_ && hud_map_has_draw_ && copy && copy == hud_map_copy_;
    const auto decision = view_hold::DecideMap(hud_map_capture_, sample, hud_map_deadline_, can_hold);
    if (decision == view_hold::Decision::kHold) {
      plume::RenderCommandList* list = OpenFrameList();
      scene_.BeforeHudMapReplay(list);
      if (resolve_.ReplayHudMap(*copy, hud_map_written_, list)) {
        FlushHudMapRecords(MapRecord::kHeld);
        ExecuteProfiledRecord(header, payload, MapRecord::kHeld);
        hud_map_seen_ = true;
        return true;
      }
    }
    FlushHudMapRecords(MapRecord::kDeferred);
    ExecuteProfiledRecord(header, payload);
    const uint64_t written = copy ? resolve_.HudMapWritten(*copy) : 0;
    hud_map_written_ = view_hold::ValidMapSample(sample) ? written : 0;
    hud_map_seen_ = hud_map_written_ != 0;
    if (hud_map_seen_) {
      hud_map_copy_ = copy;
      hud_map_capture_ = sample;
      hud_map_deadline_ = view_hold::MapDeadline(sample, hud_map_deadline_, decision);
    }
    return true;
  }

  // Buffer a short, contiguous run of radar-only draws and clears. A fence,
  // lock, foreign render target or different resolve flushes the stock work
  // in order. No decision depends on guessing the destination in advance.
  constexpr size_t kMaxBufferedBytes = 512 * 1024;
  if (hud_map_buffering_ && !(header.flags & kRecordSync) &&
      hud_map_records_.size() + header.size <= kMaxBufferedBytes) {
    const bool draw = header.type == RecordType::kDraw && RadarDraw(payload);
    const bool clear = header.type == RecordType::kClear &&
                       RadarClear(*reinterpret_cast<const ClearRecord*>(payload));
    if (draw || clear) {
      const size_t offset = hud_map_records_.size();
      hud_map_records_.resize(offset + header.size);
      uint8_t* dest = hud_map_records_.data() + offset;
      std::memcpy(dest, &header, sizeof(header));
      std::memcpy(dest + sizeof(header), payload, header.size - sizeof(header));
      hud_map_has_draw_ |= draw;
      return true;
    }
  }
  if (hud_map_buffering_) FlushHudMapRecords(MapRecord::kDeferred);
  if (header.type == RecordType::kPresent) {
    if (!hud_map_seen_) hud_map_written_ = 0;
    hud_map_seen_ = false;
    hud_map_owner_ = 0;
    hud_map_sample_.reset();
  }
  return false;
}

void Renderer::ExecuteRecord(const RecordHeader& header, const uint8_t* payload, MapRecord map_record) {
  const auto type = static_cast<size_t>(header.type);
  if (type < std::size(records_)) {
    ++records_[type];
  }
  // The render thread is the only writer: a plain store, not a locked add
  // (the hang check reads it from another thread).
  records_executed_.store(records_executed_.load(std::memory_order_relaxed) + 1,
                          std::memory_order_relaxed);
  trace_.OnRecord(guest_frames_, header, payload);
  // Scene records open the guest frame's list; the present closes it.
  switch (header.type) {
    case RecordType::kPresent: {
      const auto& record = *reinterpret_cast<const PresentRecord*>(payload);
      const GuestHitchTiming guest_timing = record.hitch;
      const uint32_t slot = frames_.slot();
      ++guest_frames_;
      if (validate_) {
        validator_.OnPresent(record);
      }
      present_tag_ = record.tag;  // capture mode
      if ((present_tag_ & mc::cinematic::capture::kTagCapture) && frames_.is_open() &&
          mc::cinematic::CaptureVisualConfig().Samples(present_tag_ & mc::cinematic::capture::kTagUpdateMask)) {
        scene_.CollectVisualSources(capture_readback_.visual_sources());
      }
      if (frames_.is_open() && gfx_preset::warming_scene.load(std::memory_order_relaxed)) {
        const auto preset = gfx_preset::Current();
        bool rt_ready = true;
        if (gfx_preset::NeedsRt(preset) && rt_scene_.Needs().any()) {
          rt_ready = car_rt_.View().scene_valid;
          if (rt_ready && rt_scene_.CityWanted()) {
            const auto city = city_rt_.stats();
            rt_ready = city.instances != 0 && city.loading == 0;
          }
        }
        const uint64_t generation = scene_.PresetGeneration();
        //
        if (generation == gfx_preset::Generation() && rt_ready && scene_.SawPresetAnchor() &&
            !passes_.precache().Pending() && !pipelines_.PendingDraws()) {
          gfx_preset::warm_frame_generation.store(generation + 1, std::memory_order_release);
        } else {
          gfx_preset::warm_frame_generation.store(0, std::memory_order_release);
        }
      } else if (gfx_preset::warming_scene.load(std::memory_order_relaxed)) {
        gfx_preset::warm_frame_generation.store(0, std::memory_order_release);
      }
      // CHECK: Match these renderer update tags against frames.csv on D3D12 and Vulkan.
      if ((present_tag_ & mc::cinematic::capture::kTagCapture) && frames_.is_open() &&
          capture_preset_generation_ != scene_.PresetGeneration()) {
        capture_preset_generation_ = scene_.PresetGeneration();
        REXLOG_INFO("[preset] capture update {} uses {}", present_tag_ & mc::cinematic::capture::kTagUpdateMask,
                    gfx_preset::Id(scene_.RenderedPreset()));
      } else if (!(present_tag_ & mc::cinematic::capture::kTagCapture)) {
        capture_preset_generation_ = ~uint64_t{0};
      }
      gi_pixel_.CapturePresent(present_tag_, device_, frames_);
      scene_.OnPresent();
      census_.OnPresent();
      present_.OnGuestPresent(record);
      scene_.NotePresentedPicture(mc::ultrawide::Active() ? present_.GuestFront() : TextureFetch{});
      // The guest waits for this record (kRecordSync); ReleaseGuest may let it go sooner.
      release_sequence_ = (header.flags & kRecordSync) != 0 ? header.sequence : 0;
      present_target_ = record.target_qpc;
      present_skipped_refresh_ = (record.flags & kPresentSkippedRefresh) != 0;
      present_update_seq_ = record.update_seq;
      present_xell_paced_ = (record.flags & kPresentXeLLPaced) != 0;
      ExecutePresent(PresentSource::kGuest);
      ApplyTrafficFrame(header, payload, ao_);
      static_assert(Scene::kReportInterval == cpu_timing::kWindowFrames);
      cpu_timing::FinishFrame(guest_frames_);
      present_tag_ = 0;
      present_target_ = 0;
      present_skipped_refresh_ = false;
      present_update_seq_ = 0;
      present_xell_paced_ = false;
      release_sequence_ = 0;
      if (check_release_) {
        GuestMemory::MarkReleased(false);
        released_accesses_ += GuestMemory::TakeReleasedAccesses();
      }
      TraceHitch(guest_timing, slot);
      return;
    }
    case RecordType::kDraw: {
      const cpu_timing::Scope cpu_scope(cpu_timing::Section::kDrawDispatch);
      if (validate_) {
        validator_.OnDraw(payload);
      }
      census_.OnDraw(payload);
      scene_.OnDraw(payload, OpenFrameList(), map_record == MapRecord::kHeld);
      if (map_record != MapRecord::kHeld) MaybeFlushBatch();
      textures_.DrawExecuted();
      if (textures_.prefetching()) {
        if (map_record == MapRecord::kLive) PrefetchTextures(header);
      } else if (prefetch_live_) {
        // The burst is over: the next one starts from the record it is on then.
        prefetch_live_ = false;
        prefetch_position_ = 0;
        prefetch_ahead_ = 0;
      }
      return;
    }
    case RecordType::kClear: {
      const auto& record = *reinterpret_cast<const ClearRecord*>(payload);
      if (validate_) {
        validator_.OnClear(record);
      }
      if (map_record == MapRecord::kHeld) return;
      plume::RenderCommandList* list = OpenFrameList();
      PerfScope label(markers_, list, "Clear", PerfMarkers::kEvent);
      scene_.OnClear(record, list);
      return;
    }
    case RecordType::kResolve: {
      const auto& record = *reinterpret_cast<const ResolveRecord*>(payload);
      if (validate_) {
        validator_.OnResolve(record);
      }
      if (map_record == MapRecord::kHeld) return;
      plume::RenderCommandList* list = OpenFrameList();
      PerfScope label(markers_, list, "Resolve", PerfMarkers::kEvent);
      const hitch::Scope timing(hitch::Event::kResolve);
      scene_.OnResolve(record, list);
      return;
    }
    case RecordType::kTilingBegin: {
      const auto& record = *reinterpret_cast<const TilingBeginRecord*>(payload);
      if (validate_) {
        validator_.OnTilingBegin(record);
      }
      scene_.OnTilingBegin(record, OpenFrameList());
      return;
    }
    case RecordType::kTilingEnd: {
      const auto& record = *reinterpret_cast<const TilingEndRecord*>(payload);
      if (validate_) {
        validator_.OnTilingEnd(record);
      }
      auto* list = OpenFrameList();
      const hitch::Scope timing(hitch::Event::kResolve);
      scene_.OnTilingEnd(record, list);
      return;
    }
    case RecordType::kFence:
      // The guest may reuse what the records before this fence named once it is published: no
      // decode of theirs may still be reading it.
      textures_.QuiesceDecodes(header.sequence);
      ExecuteFence(*reinterpret_cast<const FenceRecord*>(payload));
      return;
    case RecordType::kLock: {
      // The write-back reads the products on the GPU: what this frame recorded
      // so far (the resolves among it) goes to the queue first, as a batch.
      const auto& lock = *reinterpret_cast<const LockRecord*>(payload);
      resolve_.OnLock(lock, [this, &lock] {
        if (frames_.is_open()) {
          markers_.Push(frames_.list(), "LockWriteBack", PerfMarkers::kEvent);
          scene_.BeforeFlush(frames_.list());
          // The encodes still waiting write bytes the write-back copies.
          resolve_memory_.FlushForLock(frames_.list(), lock.address, lock.size);
          pass_timing_.Mark(frames_.list(), "lock write-back");
          markers_.Pop(frames_.list(), PerfMarkers::kEvent);
          // The labels open here (Frame, Scene) stay open across the flush and end in the
          // frame's next list, on the same queue: the frame keeps one Frame.
          plume::RenderCommandSemaphore* batch_done = nullptr;
#if defined(LARECOMP_GPU_HAS_METAL)
          // Plume's Metal resources are untracked and its barriers end with their command
          // list, so the write-back's own list has to wait for this batch explicitly.
          batch_done = resolve_memory_.BatchDoneSemaphore();
#endif
          plume::RenderCommandList* next = frames_.FlushBatch(batch_done);
          if (!next) {
            markers_.Drop();
          } else {
            resolve_memory_.ReadbackWaitsFor(batch_done);
          }
          pass_timing_.ResumeList(next);
          scene_.OnListChanged(next);
        }
      });
      return;
    }
    case RecordType::kComposite: {
      // Ultrawide: the guest's hooks around the draw of the world icons, and around each piece of
      // the HUD, use the composite record as a one-way message to the render thread
      // (mc_engine/display/ultrawide.h, IsUiMessage): not a composition, no list to open.
      const uint32_t bucket = reinterpret_cast<const CompositeRecord*>(payload)->bucket;
      if (ApplyTrafficFrame(header, payload, ao_)) {
        return;
      }
      if (bucket == hud_map_hold::kBegin || bucket == hud_map_hold::kSample || bucket == hud_map_hold::kEnd) {
        return;
      }
      if (env_hold::IsMarker(bucket)) {
        const auto& marker = *reinterpret_cast<const CompositeRecord*>(payload);
        env_hold::Eye eye;
        if (header.size >= sizeof(RecordHeader) + sizeof(EnvMarkerRecord)) {
          eye = reinterpret_cast<const EnvMarkerRecord*>(payload)->eye;
        }
        scene_.OnEnvMarker(bucket, marker.tag, eye, OpenFrameList());
        return;
      }
      if (mirror_view::IsMarker(bucket)) {
        // The rear view mirror's phase (mirror_view.h): the markers need the open list (the view's pass, its resolve), unlike the UI messages below, which only set flags. They are on the
        // same side channel (top byte 0x7F), so they are told first.
        plume::RenderCommandList* list = OpenFrameList();
        PerfScope label(markers_, list, mirror_view::IsBeginMarker(bucket) ? "MirrorViewBegin" : "MirrorViewEnd", PerfMarkers::kEvent);
        scene_.OnMirrorMarker(bucket, reinterpret_cast<const CompositeRecord*>(payload)->tag, list);  // the begin's tag: the field this phase's camera was built with
        return;
      }
      if (mc::ultrawide::IsUiMessage(bucket)) {
        scene_.OnUiMessage(bucket);
        return;
      }
      plume::RenderCommandList* list = OpenFrameList();
      PerfScope label(markers_, list, "Composite", PerfMarkers::kEvent);
      scene_.OnComposite(*reinterpret_cast<const CompositeRecord*>(payload), list);
      return;
    }
    case RecordType::kOcclusion:
      occlusion_.OnRecord(*reinterpret_cast<const OcclusionRecord*>(payload));
      return;
    case RecordType::kPad:
    case RecordType::kCount:
      break;
  }
  REXLOG_ERROR("[gpu] render thread: unexpected record type {}", static_cast<uint32_t>(type));
}

// The render thread is the guest's GPU: everything captured before
// the fence was inserted has been executed by now -- the render thread reads
// what a record names from guest memory while executing it -- so the guest may
// reuse that memory. Publishing the value is what lets it.
void Renderer::ExecuteFence(const FenceRecord& record) {
  if (mcla::native_gfx::nocp::PublishOwnedRetiredFence(record.device, record.value)) {
    fences_published_.fetch_add(1, std::memory_order_relaxed);
    last_fence_.store(record.value, std::memory_order_relaxed);
    return;
  }
  // Only after Shutdown handed the write back, while this thread stops: the
  // vblank thread already retires everything.
  if (fences_not_held_++ == 0) {
    REXLOG_WARN("[gpu] render thread: fence {} of device {:#010x} arrived while the retired "
                "fence is not held by this renderer; not published",
                record.value, record.device);
  }
}

void Renderer::PrefetchTextures(const RecordHeader& executing) {
  if (!frames_.is_open()) {
    return;
  }
  prefetch_live_ = true;
  CommandStream& stream = thread_.stream();
  // Never behind the record that just ran (it is still the stream's current one: Release comes
  // after Execute). A draw that ran was one that had been offered, if the position was ahead of it.
  const uint64_t here = stream.consumer_position() + executing.size;
  if (prefetch_position_ < here) {
    prefetch_position_ = here;
    prefetch_ahead_ = 0;
  } else if (prefetch_ahead_ > 0) {
    --prefetch_ahead_;
  }
  for (uint32_t budget = kPrefetchScanRecords;
       budget != 0 && prefetch_ahead_ < kPrefetchAheadDraws; --budget) {
    const uint64_t before = prefetch_position_;
    const RecordHeader* next = stream.Peek(&prefetch_position_);
    if (!next) {
      break;
    }
    if (next->type == RecordType::kPresent) {
      // The frame ends there: the next one's draws are looked at once it has started.
      prefetch_position_ = before;
      break;
    }
    if (next->type == RecordType::kDraw) {
      scene_.PrefetchTextures(next->sequence, reinterpret_cast<const uint8_t*>(next + 1));
      ++prefetch_ahead_;
    }
  }
}

void Renderer::AdvanceFrame() {
  frames_.Advance();
  ReadCityTiming(frames_.slot());
}

void Renderer::ReadCityTiming(uint32_t slot) {
  if (!timing_.CityBuildPending(slot)) return;
  const auto sample = timing_.ReadCityBuild(slot, device_.IsLost());
  city_rt_.ObserveBuildGpu(sample.ns, sample.triangles);
  if (auto& pending = pending_hitches_[slot]; pending) {
    hitch::Log(*pending, sample.ns, hitch_limit_.TakeSuppressed());
    pending.reset();
  }
}

void Renderer::TraceHitch(const GuestHitchTiming& timing, uint32_t slot) {
#if defined(LARECOMP_GPU_HAS_METAL)
  metal_hitch_sampler::RenderFrame(guest_frames_);
#endif
  if (cycles::NsPerCycle() == 0.0) cycles::Measure();
  const uint64_t now = cycles::Now();
  const auto ms = [](uint64_t count) { return cycles::ToNs(count) / 1e6; };
  const auto delta = [](uint64_t total, uint64_t& last) { return total - std::exchange(last, total); };
  const auto& load = CurrentThreadLoad();
  const double wall = hitch_last_cycles_ && now >= hitch_last_cycles_ ? ms(now - hitch_last_cycles_) : 0.0;
  hitch_last_cycles_ = now;
  const double idle = ms(delta(load.idle_total(), hitch_idle_cycles_));
  const double wait = ms(delta(load.gpu_wait_total(), hitch_wait_cycles_));
  const double present = ms(delta(load.gpu_wait_total(GpuWaitKind::kPresentCall), hitch_present_cycles_));
  const auto events = hitch::Take();
  auto io = hitch::ReadWorker(hitch::Work::kPipelineIo);
  io.done_us = delta(io.done_us, hitch_io_us_);
  auto pack = hitch::ReadWorker(hitch::Work::kShaderPack);
  pack.done_us = delta(pack.done_us, hitch_shader_us_);
  auto city = hitch::ReadWorker(hitch::Work::kCityRead);
  city.done_us = delta(city.done_us, hitch_city_read_us_);
  const double guest = ms(timing.swap_cycles);
  const double guest_median = guest_cadence_.median_ms();
  const double render_median = render_cadence_.median_ms();
  const bool guest_hitch = guest_cadence_.Observe(guest);
  const bool render_hitch = render_cadence_.Observe(wall);
#if defined(LARECOMP_GPU_HAS_METAL)
  const auto token = frames_.TakeMetalLog(slot);
  const auto menu = view_context::UseStampedMenu() ? view_context::Current().menu
                                                    : larecomp::keyboard::CurrentMenuState();
  metal_frame_log::SetFeedback(token, temporal_.MetalAutoFeedback(
      guest_frames_ - 1, scene_.last_frame_had_scene() && menu == gbuffer::MenuState::kNone));
  metal_log_contract::RecordFrame(
      bool(token),
      [&] {
        const auto total = metal_compile_counts::session.Read();
        const double pacing = events[size_t(hitch::Event::kPace)].ms;
        metal_frame_log::FinishCpu(token, guest_frames_ - 1, wall,
                                   std::max(0.0, wall - idle - wait - pacing), false, total[0],
                                   total[1], total[2]);
      },
      [&] {
        const auto total = metal_compile_counts::session.Read();
        REXLOG_INFO("[gpu] Metal frame={} shaders={} graphics_pipeline={} compute_pipeline={}",
                    guest_frames_ - 1, total[0], total[1], total[2]);
      });
  if (MetalFxAutoFpsLimit(0) > 0) temporal_.ProcessMetalAutoFeedback();
#endif
  if (!guest_hitch && !render_hitch && timing.step_ms <= 50.0) return;
  const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  if (!hitch_limit_.Allow(uint64_t(now_ms))) return;

  const double pacing = events[size_t(hitch::Event::kPace)].ms;
  const hitch::Frame sample{
      .id = guest_frames_ - 1, .guest_ms = guest, .guest_step_ms = timing.step_ms,
      .capped_ms = timing.capped_ms, .guest_present_wait_ms = ms(timing.previous_present_wait_cycles),
      .guest_fence_wait_ms = double(timing.fence_wait_ns) / 1e6,
      .guest_stream_wait_ms = ms(timing.stream_wait_cycles),
      .render_ms = wall, .render_work_ms = std::max(0.0, wall - idle - wait - pacing),
      .idle_ms = idle, .gpu_wait_ms = std::max(0.0, wait - present), .present_ms = present,
      .guest_median_ms = guest_median, .render_median_ms = render_median,
      .pipeline_io = io, .shader_pack = pack, .city_read = city, .events = events};
  // CHECK: the render interval includes any earlier deferred present executed on this thread.
  // A city build's GPU time belongs to this slot and is logged after its existing fence wait.
  if (timing_.CityBuildPending(slot) &&
      events[size_t(hitch::Event::kCityBuild)].count != 0) {
    pending_hitches_[slot] = sample;
  } else {
    hitch::Log(sample, 0, hitch_limit_.TakeSuppressed());
  }
}

plume::RenderCommandList* Renderer::OpenFrameList() {
  if (frames_.is_open()) {
    return frames_.list();
  }
  if (!presenting_) {
    // A guest frame starts: nothing of it is recorded, so the HDR setting can change the output now
    // (from a present the back buffer is already acquired: ExecutePresent does it before that).
    // The order of the live changes at a frame boundary: this one first (GPU idle, the swap chain
    // made again, the window's size published again), then Scene::BeginFrame: the render scale and
    // the upscaler path (TemporalSystem::BeginFrame, which reads the size published here), then the
    // MSAA level (MsaaLevel::BeginFrame, after the path's own change).
    ApplySwapChainSettings();
    // The HUD fade, after the output is settled: it asks for the layers and the compose.
    ApplyUiFade();
  }
  if (fg_.PresentationBlocked()) return nullptr;
  plume::RenderCommandList* list = frames_.Begin();
  if (!list) {
    return nullptr;
  }
  const uint32_t slot = frames_.slot();
  device_.BeginFrame();
  // A guest frame starts here for the latency reducer (not an idle present's list).
  latency::OnRenderFrameOpen();
  // Outside any render pass: timestamp pool reset, one-time heap transitions.
  timing_.BeginFrame(device_, list, slot);
  pass_timing_.BeginFrame(list, slot, guest_frames_);
  if (device_.IsLost()) {
    frames_.Abandon();
    return nullptr;
  }
  heap_.RecordPendingBarriers(list);
  occlusion_.BeginFrame(list, slot);
  const bool xess = swap_chain_.using_xess_proxy();
  temporal_.RequestVectorsForXessFrameGeneration(xess);
  layers_.Request(FrameLayers::kRequesterXessFrameGeneration, xess);
  if (!xess) xess_inputs_.Release(passes_, frames_);
  scene_.BeginFrame(list, slot);
  if (device_.IsLost()) {
    frames_.Abandon();
    return nullptr;
  }
  // After the caches' own frame start, before any record of the frame: what
  // the budget releases is retired behind this frame's submission.
  vram_.BeginFrame();
  markers_.BeginFrame();
  markers_.Push(list, "Frame", PerfMarkers::kFrame);
  markers_.Push(list, "Scene", PerfMarkers::kPhase);
  return list;
}

void Renderer::MaybeFlushBatch() {
  if (batch_draws_ == 0 || !frames_.is_open() || scene_.draws_since_flush() < batch_draws_) {
    return;
  }
  scene_.BeforeFlush(frames_.list());
  plume::RenderCommandList* next = frames_.FlushBatch();
  if (!next) {
    markers_.Drop();
  }
  pass_timing_.ResumeList(next);
  scene_.OnListChanged(next);
}

void Renderer::SubmitFrameWithoutPresent() {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kEndOfList);
  fg_.NoteRealPresent(false);
  if (!frames_.is_open()) {
    return;
  }
  if (fg_.PresentationBlocked()) {
    scene_.EndFrame(nullptr);
    frames_.Abandon();
    markers_.Drop();
    return;
  }
  const auto xell_frame = latency::XellPresentRecord(thread_.stream());
  latency::MarkXell(xell_frame, latency::FramePhase::kRenderSubmitStart);
  plume::RenderCommandList* list = frames_.list();
  const uint32_t slot = frames_.slot();
  markers_.Pop(list, PerfMarkers::kPhase);  // Scene
  markers_.Push(list, "EndOfFrame", PerfMarkers::kPhase);
  scene_.EndFrame(list);
  markers_.PopAll(list);
  timing_.CompleteFrame(list, slot);
  pass_timing_.CompleteFrame(list, slot);
  if (frames_.Submit(nullptr, 0, nullptr, 0)) {
    timing_.OnSubmitted(slot, /*present=*/false);
    pass_timing_.OnSubmitted(slot);
    occlusion_.OnSubmitted(slot);
    latency::OnRenderSubmitted();
    latency::MarkXell(xell_frame, latency::FramePhase::kRenderSubmitEnd);
  }
  AdvanceFrame();
  // The slot about to be recorded had its fence waited by Advance.
  upload_.ResetSlot(frames_.slot());
  occlusion_.SetSunVisibility(clouds_.SunGlareVisibility());
  occlusion_.OnSlotReady(frames_.slot());
}

void Renderer::OnIdle() {
  if (shutting_down_.load(std::memory_order_acquire) || device_.IsLost()) {
    ReportDeviceLost();
    return;
  }
  if (mc::cinematic::CaptureVisualDrainRequested()) frames_.WaitPreviousFrame();
  if (guest_has_presented_ &&
      std::chrono::steady_clock::now() - last_guest_present_ < kGuestActiveWindow) {
    // The guest is swapping; its presents carry the overlay.
    return;
  }
  if (frames_.is_open()) {
    // A guest frame is being recorded (the guest stopped between its first
    // scene record and its present, e.g. while loading): presenting now would
    // cut it in half. The overlay waits for the guest's present.
    return;
  }
  // The guest is quiet (not started yet, or stalled): keep the UI passes coming
  // and present when there is something new to show. No frame is open, so this is a boundary where
  // the HDR setting is applied (and what it changed is shown).
  // (A change of the HUD fade shows at an idle present too.)
  const bool swap_chain_changed = ApplySwapChainSettings();
  const bool ui_changed = ApplyUiFade();
  overlay_host_->RequestPass();
  const bool first_frame = presented_ == 0;
  const bool resize = resize_requests_.load(std::memory_order_acquire) != 0 ||
                      swap_chain_.recovery_requested();
  if (first_frame || resize || swap_chain_changed || ui_changed || overlay_.HasNewContent()) {
    ExecutePresent(PresentSource::kIdle);
  }
}

bool Renderer::WantsSwapChainVsync() const {
  if (fg_.active()) {
    return fg_.WantsVsync();
  }
  return dlssg_.active() ? dlssg_.WantsVsync() : larecomp::settings::mcla_gpu_vsync.Get();
}

bool Renderer::RebuildSwapChain() {
  if (ShuttingDown() || device_.IsLost()) return false;
  if (!DrainXellForChainChange()) return false;
  if (dlssg_.active()) {
    // DLSS frame generation must be off before any change of the window, and the proxy chain is not
    // resized: it is switched off, which makes the chain again, plain, at the window's size; frame
    // generation comes back by itself once the window has been still (DlssFrameGeneration::kSettle).
    return SwitchDlssFrameGeneration(DlssFrameGeneration::Change::kOff, /*resize=*/true) &&
           !swap_chain_.empty();
  }
  // With frame generation the pacer presents: it stops first, and the present queue's work (every
  // image it copied or presented) is waited for.
  const FrameGeneration::PauseScope pause(fg_);
  if (!pause) return false;
  // The back buffers are about to be released (and on D3D12 Release()d by
  // Plume's resize): nothing in flight may still write them.
  frames_.WaitIdle();
  if (device_.CheckLost("before swap chain rebuild")) return false;
  // Vulkan's swap chain handle changes inside: the latency reducer's calls wait for it.
  latency::SwapChainChange latency_change;
  const bool had_xess = swap_chain_.using_xess_proxy();
  const bool rebuilt = swap_chain_.Rebuild();
  if (had_xess && !swap_chain_.using_xess_proxy()) {
    FailXessProxy(XessProxyFailure::kRebuild);
    dlss::SwapChainRecreated();
  }
  if (!rebuilt) {
    return false;
  }
  if (swap_chain_.sdr_transport()) {
    hdr_metadata_sent_ = false;
  }
  // The new size is what the render scale is measured against from the next frame boundary on
  // (temporal.cpp ReadRenderScale: with the screen's scale or an FSR1 preset the images follow).
  PublishWindowSize(swap_chain_.width(), swap_chain_.height());
  return true;
}

#if defined(_WIN32)
void Renderer::UpdateComposedPresentCeiling() {
  if (!may_use_composed_copy_) {
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (now < composed_monitor_poll_) {
    return;
  }
  const bool first = composed_monitor_poll_ == std::chrono::steady_clock::time_point{};
  composed_monitor_poll_ = now + std::chrono::seconds(1);
  // Win32 Vulkan present modes do not report DWM's composition path. Assume copy on this
  // adapter and window combination.
  const bool exclusive = mcla::display::WantedMode() == mcla::display::Mode::kExclusive;
  const bool enabled = larecomp::settings::mcla_gpu_vk_present_pacing.Get();
  const auto window = swap_chain_.window();
  const uint32_t refresh_hz = enabled && !exclusive && window ? ReadDisplayRefreshHz(window) : 0;
  const uint32_t ceiling = render_wait::ComposedPresentCeiling(exclusive, enabled, refresh_hz);
  const uint32_t previous = composed_present_ceiling_.exchange(ceiling, std::memory_order_relaxed);
  if (first || previous != ceiling) {
    REXLOG_INFO("[gpu] Vulkan composed present ceiling: {} FPS (refresh {} Hz, exclusive {}, switch {})",
                ceiling, refresh_hz, exclusive, enabled);
  }
}
#endif

void Renderer::PresentNow(uint32_t image, PresentSource source, int64_t target, int64_t due,
                          int64_t ready, uint64_t guest_present, uint64_t update_seq, uint64_t latency_frame,
                          latency::FrameId xell_frame, PresentPath path, int64_t prior_deadline_wait
#if defined(LARECOMP_GPU_HAS_METAL)
                          , const metal_frame_log::Token& metal_log
#endif
                          ) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kPresent);
#if defined(_WIN32)
  const uint32_t ceiling = composed_present_ceiling();
  const bool pace_present = ceiling != 0 && !dlssg_.active();
  if (pace_present) {
    // The game clock normally sets the cadence. Guard late, unscheduled and idle presents at the
    // actual call too, before acquiring the swap chain lock, so catch-up cannot bunch presents.
    const int64_t earliest = render_wait::ComposedPresentDue(last_composed_present_, QpcFrequency(), ceiling);
    if (QpcNow() < earliest) {
      WaitForPresentDeadline(earliest);
      due = earliest;
    }
  }
#endif
  latency::OnPresentBegin(latency_frame);
#if defined(_WIN32)
  if (pace_present) {
    last_composed_present_ = QpcNow();
  }
#endif
  const auto card_session = performance::ActiveSession();
  int64_t present_at = 0;
  latency::MarkXell(xell_frame, latency::FramePhase::kPresentStart);
  const bool xess_ready = latency::XellOwnsPacing() && latency::XellFgHandoverReady();
  const bool can_present = swap_chain_.BeforeXessPresent(xell_frame, xess_ready);
  if (!can_present && !device_.IsLost()) FailXessProxy(XessProxyFailure::kPresent);
  const PresentResult result = can_present
      ? swap_chain_.Present(image, path, card_session ? &present_at : nullptr
#if defined(LARECOMP_GPU_HAS_METAL)
                            , metal_log
#endif
                            )
      : PresentResult::kDropped;
  g_guest_presenting.Record(source == PresentSource::kGuest,
      result == PresentResult::kPresented ? PresentPacingAvailability::Event::kPresented
                                          : PresentPacingAvailability::Event::kSkipped,
      PresentPacingAvailability::Clock::now());
  if (result == PresentResult::kPresented && larecomp::settings::debug_menu.Get() &&
      larecomp::settings::mcla_gpu_frame_timing.Get()) {
    static bool logged_first_present = false;
    if (!logged_first_present) {
      logged_first_present = true;
      if (const auto elapsed = larecomp::os::ProcessUptimeMilliseconds())
        REXLOG_INFO("[gpu] first present: {:.3f} ms after process start", *elapsed);
    }
  }
  if (result == PresentResult::kPresented) swap_chain_.AfterXessPresent();
  latency::MarkXell(xell_frame, latency::FramePhase::kPresentEnd);
  latency::DiscardXell(xell_frame);
  fg_.NoteRealPresent(result == PresentResult::kPresented);
  latency::OnPresentEnd(latency_frame);
  if (path != PresentPath::kDefault) {
    ReportDroppedPresents(present_drops_.OnPresent(result, PresentDrops::Clock::now()));
  }
  if (result == PresentResult::kDropped) {
    // The render submission and its fence still live in the ring. No image was
    // queued for display, so there are no present statistics for this frame.
    return;
  }
  const bool card_present = card_session && result == PresentResult::kPresented;
  const bool dlss = dlssg_.active();
  if (card_present) {
    const auto mode = dlss ? performance::Mode::kDlss : performance::Mode::kNative;
    performance::Publish(card_session, performance::Present{present_at, mode});
  }
  if (dlss) {
    dlssg_.AfterPresent(card_present ? card_session : 0, present_at);
  }
  if (result == PresentResult::kFailed) {
    // SwapChain recorded the failure for recovery; check whether the device itself was lost.
    device_.CheckLost("swap chain present");
  }
  if (source != PresentSource::kGuest) {
    return;
  }
  const PresentObserver observer = g_present_observer.load(std::memory_order_acquire);
  if (target == 0 && !observer) {
    return;
  }
  backend::PresentStatistics stats;
  const bool have_stats = swap_chain_.QueryPresentStatistics(stats);
  if (target != 0) {
    schedule_.NotePresented(have_stats ? stats.present_count : 0, target, due, ready,
                            prior_deadline_wait);
  }
  if (have_stats && stats.statistics) {
    schedule_.NoteOnScreen(stats.on_screen_present, stats.sync_qpc, stats.sync_refresh);
  }
  if (observer) {
    PresentObservation observation;
    observation.guest_present = guest_present;
    observation.update_seq = update_seq;
    if (have_stats) {
      observation.present_count = stats.present_count;
      observation.statistics = stats.statistics;
      observation.on_screen_present = stats.on_screen_present;
      observation.present_refresh = stats.present_refresh;
      observation.sync_refresh = stats.sync_refresh;
      observation.sync_qpc = stats.sync_qpc;
    }
    observation.target_qpc = target;
    observation.due_qpc = due;
    observation.ready_qpc = ready;
    observer(observation);
  }
}

void Renderer::ReportDroppedPresents(uint64_t count) const {
  if (count != 0) {
    REXLOG_INFO("[gpu] present nowait: dropped_present_count={} dropped_present_total={}",
                count, present_drops_.total());
  }
}

int64_t Renderer::FlushDeferredPresent(bool wait, bool measure_deadline_wait) {
  if (!deferred_.pending) {
    return 0;
  }
  const DeferredPresent d = deferred_;
  deferred_ = {};
  if (device_.IsLost()) {
    g_guest_presenting.Record(true, PresentPacingAvailability::Event::kSkipped,
                              PresentPacingAvailability::Clock::now());
    latency::DiscardXell(d.xell_frame);
    return 0;
  }
  int64_t deadline_wait = 0;
  if (wait) {
    const int64_t begin = measure_deadline_wait ? QpcNow() : 0;
    WaitForPresentDeadline(d.due);
    if (measure_deadline_wait) deadline_wait = DeadlineWaitTicks(begin, QpcNow(), d.due);
  }
  const hitch::Scope timing(hitch::Event::kDeferredPresent);
  PresentNow(d.image, PresentSource::kGuest, d.target, d.due, d.ready, d.guest_present,
             d.update_seq, d.latency_frame, d.xell_frame, d.path, d.prior_deadline_wait
#if defined(LARECOMP_GPU_HAS_METAL)
             , d.metal_log
#endif
             );
  return deadline_wait;
}


bool Renderer::WantsSdrTransport() const {
#if defined(_WIN32)
  if (!may_use_composed_copy_) {
    return false;
  }
  return SdrTransportEligible(may_use_composed_copy_,
                              mcla::display::WantedMode() == mcla::display::Mode::kWindowed,
                              larecomp::settings::mcla_gpu_vk_sdr_hdr_transport.Get());
#else
  return false;
#endif
}

bool Renderer::ApplySwapChainSettings() {
  if (xess_chain_drain_) xess_chain_drain_ = KeepXellChainDrain(true, swap_chain_.NeedsRebuild());
  if (MaybeForceSwapChainLoss()) return true;
  return ApplySwapChainBoundary([this] { return swap_chain_.lost(); },
                                [this] { return RecoverSwapChain(); },
                                [this] { return ApplyHdrSetting(); },
                                [this] { return ApplyFrameGenerationSetting(); });
}

bool Renderer::MaybeForceSwapChainLoss() {
  const int after = larecomp::settings::mcla_gpu_force_swap_chain_loss.Get();
  if (after <= 0 || forced_swap_chain_loss_ || guest_presents_ < static_cast<uint64_t>(after) ||
      swap_chain_.empty() || FrameGenerationWindowHidden() || fg_.PresentationBlocked()) {
    return false;
  }
  if (!DrainXellForChainChange()) return false;
  forced_swap_chain_loss_ = true;
  if (dlssg_.active()) {
    REXLOG_WARN("[gpu] forced swap chain loss skipped: DLSS frame generation owns the swap chain");
    return false;
  }
  FlushDeferredPresent(/*wait=*/true);
  const FrameGeneration::PauseScope pause(fg_);
  if (!pause) {
    REXLOG_WARN("[gpu] forced swap chain loss skipped: frame generation pacer did not park and drain");
    return false;
  }
  frames_.WaitIdle();
  if (device_.CheckLost("before forced swap chain loss")) return false;
  {
    latency::SwapChainChange latency_change;
#if defined(LARECOMP_GPU_HAS_VULKAN)
    if (ActiveBackend() == Backend::kVulkan &&
        !backend::vulkan::DrainRetainedWindowQueues(
            device_.queue(), swap_chain_.native(), ffx_fg::WaitLimit(ffx_fg::PacerWait::kDrainFence))) {
      REXLOG_WARN("[gpu] forced swap chain loss skipped: Vulkan window queues did not drain");
      return false;
    }
#endif
    swap_chain_.ReleaseNativeChain();
    latency_change.Replaced(swap_chain_);
  }
  if (fg_.active()) fg_.ReportNextGeneratedPresent();
  swap_chain_retry_ = std::chrono::steady_clock::now();
  REXLOG_INFO("[gpu] forced swap chain loss after {} guest presents, frame generation {}",
              guest_presents_, fg_.active() ? "on" : "off");
  return true;
}

bool Renderer::RecoverSwapChain() {
  if (FrameGenerationWindowHidden() || fg_.PacerStopPending()) return false;
  if (!DrainXellForChainChange()) return false;
  const auto now = std::chrono::steady_clock::now();
  if (now - swap_chain_retry_ < std::chrono::seconds(1)) return false;
  swap_chain_retry_ = now;
  // The window pause clears when frame generation switches off. A lost chain
  // defers that switch, so recover it after parking the pacer even if the pause is set.
  const FrameGeneration::PauseScope pause(fg_);
  if (!pause) return false;
  frames_.WaitIdle();
  const auto previous = present_output_;
  SwapChain::Recreated result;
  {
    latency::SwapChainChange latency_change;
    result = swap_chain_.Recreate(previous, WantsSwapChainVsync());
    latency_change.Replaced(swap_chain_);
  }
  if (result == SwapChain::Recreated::kLost) {
    if (!swap_chain_lost_logged_) {
      swap_chain_lost_logged_ = true;
      REXLOG_ERROR("[gpu] the window has no swap chain and a new one could not be made; trying "
                   "again each second (nothing is presented meanwhile)");
    }
    return false;
  }
  swap_chain_lost_logged_ = false;
  dlss::SwapChainRecreated();
  fg_.OnSwapChainChanged();
  dlssg_.OnSwapChainChanged();
  AdoptSwapChain();
  hdr::SwitchDone(previous, present_output_);
  REXLOG_INFO("[gpu] the swap chain was made again after it was lost: {}x{}, {}", swap_chain_.width(),
              swap_chain_.height(), PresentOutputName(present_output_));
  return true;
}

bool Renderer::ApplyHdrSetting() {
  if (FrameGenerationWindowHidden() || fg_.PresentationBlocked()) return false;
  const bool eligible = WantsSdrTransport();
  if (!eligible) {
    sdr_transport_image_failed_ = false;
  }
  PresentOutput desired = PresentOutput::kSdr;
  std::string why;
  return hdr::SwitchWanted(swap_chain_.output(), eligible && !sdr_transport_image_failed_,
                           desired, why) && SwitchHdr(desired, why);
}

void Renderer::AdoptSwapChain() {
  // What draws into the back buffer takes the set made for its format. The set of the format the
  // chain has was built (a switch builds the one it asks for first and the chain keeps the other
  // one's only after it was in use); a chain that came back in a format neither was built for is
  // not expected, and is logged.
  const bool hdr = swap_chain_.hdr();
  const bool was_hdr = UsesNativeHdr(present_output_);
  present_output_ = swap_chain_.output();
  if (!swap_chain_.sdr_transport()) {
    passes_.ReleaseImage(sdr_transport_image_);
  }
  if (!present_.has_output(hdr)) {
    present_.BuildOutput(SwapChain::FormatFor(hdr), hdr);
  }
  if (!overlay_.has_target(hdr)) {
    overlay_.BuildTarget(SwapChain::FormatFor(hdr), hdr);
  }
  if (!present_.has_output(hdr) || !overlay_.has_target(hdr)) {
    REXLOG_ERROR("[gpu] hdr: the passes for the {} back buffer could not be made; the present and "
                 "the overlay keep the {} ones, which do not match the swap chain",
                 hdr ? "HDR10" : "SDR", present_.hdr_output() ? "HDR10" : "SDR");
  } else {
    present_.UseOutput(hdr);
    overlay_.UseTarget(hdr);
  }
  // Native HDR content controls its layers, float scene and tone map. Their failures leave
  // native HDR at stage 1 with the front buffer at paper white, as at startup.
  if (hdr) {
    // Also when frame generation already holds the layers up (frame_generation.h): the HDR scene
    // and the tone map are set up (and are no-ops when they are) whenever the output goes HDR10.
    layers_.Request(FrameLayers::kRequesterHdr, true);
    SetUpHdrScene(layers_.active());
  } else if (was_hdr && (layers_.active() || hdr_scene_.ready())) {
    layers_.Request(FrameLayers::kRequesterHdr, false);
    hdr_scene_.Release();
    hdr_tone_.Release();
  }
  // A new chain has no metadata; UpdateHdr sends it before the next present. The sizes are the
  // window's, published again as after any rebuild (RebuildSwapChain): the render scale is measured
  // against them at the next frame boundary (temporal.cpp ReadRenderScale), as after a resize.
  hdr_metadata_sent_ = false;
  PublishWindowSize(swap_chain_.width(), swap_chain_.height());
}

bool Renderer::SwitchHdr(PresentOutput desired, const std::string& why) {
  if (!DrainXellForChainChange()) return false;
  using Clock = std::chrono::steady_clock;
  const auto millis = [](Clock::time_point from, Clock::time_point to) {
    return std::chrono::duration<double, std::milli>(to - from).count();
  };
  const auto previous = swap_chain_.output();
  const char* const from_name = PresentOutputName(previous);
  const char* const to_name = PresentOutputName(desired);
  const bool to_hdr = UsesNativeHdr(desired);
  const auto begin = Clock::now();
#ifdef _WIN32
  constexpr bool parked = true;  // Windows pauses after preparing the passes.
#else
  const FrameGeneration::PauseScope fg_pause(fg_);
  const bool parked = bool(fg_pause);
#endif
  if (!ffx_fg::BeginParkedSwitch(parked, [&] {
    FlushDeferredPresent(/*wait=*/true);
    REXLOG_INFO("[gpu] hdr: switching {} -> {} ({})", from_name, to_name, why);
  })) return false;

  // 1. What can fail without leaving a trace comes first, while the old chain still runs: the
  //    passes that draw into the new back buffer's format. A set that could not be made leaves
  //    everything as it was.
  if (!present_.BuildOutput(SwapChain::FormatFor(to_hdr), to_hdr) ||
      !overlay_.BuildTarget(SwapChain::FormatFor(to_hdr), to_hdr) ||
      !present_.BuildSdrTransport(desired, SwapChain::FormatFor(true))) {
    REXLOG_ERROR("[gpu] hdr: could not switch {} -> {}: the present or overlay passes for the {} "
                 "back buffer could not be made (reason above); the output stays {}",
                 from_name, to_name, to_name, from_name);
    hdr::SwitchDone(desired, previous);
    return false;
  }
  if (to_hdr) {
    // The scene variants of the game's tone map; without them the HDR output keeps the scene at
    // paper white (logged). Loaded by OnShaderPackAttached already unless the pack was missing then.
    LoadShaderVariants();
  }
  const auto built = Clock::now();

  // 2. The swap chain, in the other format: nothing in flight may name the back buffers, and the
  //    latency reducer's calls that name the chain wait until the new one is in. With frame
  //    generation the pacer is paused for it (the new chain stays on the present queue).
#ifdef _WIN32
  const FrameGeneration::PauseScope fg_pause(fg_);
  if (!fg_pause) {
    if (RecordParkRefusal(previous, desired)) hdr::SwitchDone(desired, previous);
    return false;
  }
#endif
  frames_.WaitIdle();
  if (device_.CheckLost("before HDR swap chain recreation")) return false;
  SwapChain::Recreated result;
  const bool had_xess = swap_chain_.using_xess_proxy();
  {
    latency::SwapChainChange latency_change;
    result = swap_chain_.Recreate(desired, WantsSwapChainVsync());
    latency_change.Replaced(swap_chain_);
  }
  if (had_xess && !swap_chain_.using_xess_proxy()) FailXessProxy(XessProxyFailure::kHdr);
  dlss::SwapChainRecreated();  // D3D12 with Streamline: the plain new chain is offered again
  if (result != SwapChain::Recreated::kLost) {
    fg_.OnSwapChainChanged();  // the pacer's copy pass is for the chain's format
    dlssg_.OnSwapChainChanged();  // and DLSS frame generation's images and UI pass
  }
  const auto remade = Clock::now();

  if (result == SwapChain::Recreated::kLost) {
    // Neither format could be made. The passes keep their format for the next recovery attempt.
    REXLOG_ERROR("[gpu] hdr: switching {} -> {} left the window without a swap chain: neither the "
                 "new format nor the old one could be made; trying again each second",
                 from_name, to_name);
    swap_chain_lost_logged_ = true;
    swap_chain_retry_ = Clock::now();
    hdr::SwitchDone(desired, previous);
    return false;
  }
  // 3. What draws into the back buffer takes the new format's set, and the scene half of HDR output
  //    (layers, float scene, tone map) comes up or goes down with it.
  AdoptSwapChain();
  hdr::SwitchDone(desired, present_output_);
  const auto done = Clock::now();
  if (present_output_ == desired) {
    REXLOG_INFO("[gpu] hdr: switched {} -> {} in {:.0f} ms (passes {:.0f} ms, swap chain {:.0f} ms, "
                "layers {:.0f} ms): swap chain {}x{}, {}",
                from_name, to_name, millis(begin, done), millis(begin, built),
                millis(built, remade), millis(remade, done), swap_chain_.width(),
                swap_chain_.height(), to_name);
    return true;
  }
  REXLOG_WARN("[gpu] hdr: could not switch {} -> {} (reason above). Using {} after {:.0f} ms",
              from_name, to_name, PresentOutputName(present_output_), millis(begin, done));
  return true;
}

void Renderer::UpdateHdr() {
  if (!UsesHdr10(swap_chain_.output())) {
    return;
  }
  sdr_transport_white_ = 0.0f;
  if (swap_chain_.sdr_transport()) {
    sdr_transport_white_ = hdr::DesktopSdrWhite();
  } else {
    const HdrLevels levels = hdr::Levels();
    present_.SetHdrLevels(levels);
    overlay_.SetHdrLevels(levels);
    // The scene's curve is bent towards the display's peak (stage 3).
    float gamma_table[256];
    hdr_tone_.SetDisplay(levels, present_.GreenGammaTable(gamma_table) ? gamma_table : nullptr);
  }
  // The display tone maps towards what it is told the content reaches: the peak setting.
  const plume::RenderHdrMetadata metadata = hdr::Metadata(sdr_transport_white_);
  if (!hdr_metadata_sent_ || metadata.maxMasteringLuminance != hdr_metadata_.maxMasteringLuminance ||
      metadata.minMasteringLuminance != hdr_metadata_.minMasteringLuminance ||
      metadata.maxContentLightLevel != hdr_metadata_.maxContentLightLevel ||
      metadata.maxFrameAverageLightLevel != hdr_metadata_.maxFrameAverageLightLevel) {
    hdr_metadata_ = metadata;
    hdr_metadata_sent_ = true;
    const bool sent = swap_chain_.SetHdrMetadata(metadata);
    if (swap_chain_.sdr_transport()) {
      REXLOG_INFO("[gpu] SDR via HDR10: Windows SDR white {:.1f} nits, HDR metadata {}",
                  sdr_transport_white_, sent ? "sent" : "unavailable");
    }
    if (!sent) {
      // Once per change: Vulkan without VK_EXT_hdr_metadata lands here, the display then uses its
      // own defaults.
      REXLOG_WARN("[gpu] hdr: the display could not be told the content's levels (peak {:.0f} "
                  "nits); it uses its own",
                  metadata.maxContentLightLevel);
    }
  }
}

void Renderer::UpdateDisplayAspect() {
  // Fit the presented picture to the shape its camera was built for. Flat
  // pictures keep their source aspect inside the same outer frame.
  present_.SetDisplayAspect(scene_.last_picture_is_scene() && mc::ultrawide::Active()
                                ? mc::ultrawide::DisplayAspect()
                                : 0.0);
  // The frame the picture lies in (the ASPECT RATIO setting, mc_engine/display/frame_fit.h): the window itself
  // while the setting follows it, a smaller one in the middle with black around it for a shape the
  // window is not. A 3D picture fills the frame, any other keeps its own shape inside it.
  present_.SetFrameAspect(mc::ultrawide::DisplayAspect());
}

bool Renderer::PrepareSdrTransportImage() {
  if (!swap_chain_.sdr_transport()) {
    return true;
  }
  if (larecomp::settings::mcla_test_vk_sdr_transport_image_failure.Get()) {
    REXLOG_WARN("[gpu] testing SDR transport image allocation failure; falling back to BGRA8");
  } else if (passes_.EnsureImage(sdr_transport_image_, swap_chain_.width(), swap_chain_.height(),
                                 SwapChain::FormatFor(false), "SDR transport picture")) {
    return true;
  }
  sdr_transport_image_failed_ = true;
  return false;
}

void Renderer::ExecutePresent(PresentSource source) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kPresent);
  PresentPacingAttempt pacing_attempt(g_guest_presenting, source == PresentSource::kGuest);
  // Capture mode: a guest present tagged as a frame of the capture take must be read back (RecordPresentPass) or reported lost,
  // whichever way this function returns. An untagged present (every present, when no take runs) costs a flag test.
  capture_readback_.BeginPresent(source == PresentSource::kGuest ? present_tag_ : 0);
  struct CapturePresentScope {
    CaptureReadback& readback;
    ~CapturePresentScope() { readback.EndPresent(); }
  } capture_scope{capture_readback_};
  // A held present goes first: its back buffer is the one ahead of this
  // frame's in the chain, and nothing else may touch the chain before it.
#if defined(_WIN32)
  UpdateComposedPresentCeiling();
#endif
  bool xell_changed_chain = false;
  if (ActiveBackend() == Backend::kD3D12 && !device_.IsLost()) {
    swap_chain_.RefreshPresentTopology();
    const bool had_xess = swap_chain_.using_xess_proxy();
    const auto revision = swap_chain_.display_revision();
    const int multiplier = larecomp::settings::mcla_gpu_frame_generation_multiplier.Get();
    const bool multiplier_change = had_xess && swap_chain_.XessMultiplierNeedsChange(multiplier);
    const bool xess_requested = had_xess && !multiplier_change && !xess_chain_drain_ && !frame_generation_waits_for_xell_ &&
        !xess_proxy_failed_ && XessDisplayAllowed(swap_chain_.present_topology()) &&
        ReadFrameGenerationProvider(larecomp::settings::mcla_gpu_frame_generation.Get()) ==
            FrameGenerationProvider::kXeSS &&
        mcla::display::WantedMode() != mcla::display::Mode::kExclusive;
    latency::RequestXellFgHandover(XellHandoverRequested(
        had_xess, guest_has_presented_, xess_requested,
        had_xess && mc::cinematic::FixedStepActive(), had_xess && latency::XellPacingUnavailable()));
    if (latency::PollXellPacing(device_, swap_chain_,
        fg_.active() || dlssg_.active() || swap_chain_.using_xess_proxy() || frame_generation_waits_for_xell_,
        xess_requested, WantsSwapChainVsync(), [this] {
          const bool ok = swap_chain_.BeforeXessPresent({}, false);
          if (!ok && !device_.IsLost()) FailXessProxy(XessProxyFailure::kSuspend);
          return ok;
        }, [this] {
          FlushDeferredPresent(/*wait=*/false);
          schedule_ = {};
          present_target_ = 0;
        }, [this] {
          if (fg_.active() || dlssg_.active()) return false;
          frames_.WaitIdle();
          return !device_.CheckLost("before rebuilding the XeSS proxy");
        })) FailXessProxy(XessProxyFailure::kPacing);
    if (had_xess && swap_chain_.using_xess_proxy() && !xess_proxy_failed_) {
      if (!ApplyXessMultiplierAfterDrain(multiplier_change, latency::XellBlocksSchedule(), [&] {
            FlushDeferredPresent(false); frames_.WaitIdle();
            return !device_.CheckLost("before XeSS multiplier change");
          }, [&] { return swap_chain_.UpdateXessMultiplier(multiplier); })) FailXessProxy(XessProxyFailure::kMultiplier);
    }
    if (had_xess && !swap_chain_.using_xess_proxy()) {
      FailXessProxy(XessProxyFailure::kProxyLost);
      if (!device_.IsLost()) dlss::SwapChainRecreated();
    }
    xell_changed_chain = had_xess && revision != swap_chain_.display_revision();
  }
  const bool measure_deadline_wait = source == PresentSource::kGuest && present_target_ != 0 &&
                                     larecomp::settings::frame_pacing_recovery.Get();
  const int64_t prior_deadline_wait = FlushDeferredPresent(/*wait=*/true, measure_deadline_wait);
  tail_open_ = false;
  const latency::IdlePresentScope idle_scope(source == PresentSource::kIdle);
  struct XellPacket {
    latency::FrameId id;
    ~XellPacket() { latency::DiscardXell(id); }
  } xell{latency::XellPresentRecord(thread_.stream())};
  if (device_.IsLost()) {
    ReportDeviceLost();
    // Nothing recorded will run: drop the guest frame being recorded.
    if (frames_.is_open()) {
      scene_.EndFrame(nullptr);
      frames_.Abandon();
      markers_.Drop();
    }
    return;
  }
  if (source == PresentSource::kGuest) {
    guest_has_presented_ = true;
    last_guest_present_ = std::chrono::steady_clock::now();
  }
  if (StartsSwapChainBoundaryAtPresent(frames_.is_open(), source == PresentSource::kGuest)) {
    // OnIdle already applied the settings before asking for its present.
    ApplySwapChainSettings();
  }
  if (xell_changed_chain && !device_.IsLost() && !swap_chain_.empty()) AdoptSwapChain();
  if (fg_.PresentationBlocked() || (swap_chain_.using_xess_proxy() && FrameGenerationWindowHidden())) {
    if (FrameGenerationWindowHidden()) pacing_attempt.NoSurface();
    SubmitFrameWithoutPresent();
    ++skipped_;
    return;
  }
  struct PresentingScope {
    explicit PresentingScope(bool& flag) : flag_(flag) { flag_ = true; }
    ~PresentingScope() { flag_ = false; }
    bool& flag_;
  } presenting(presenting_);
  // Frame generation presents FIFO (or immediate by its own setting), whatever mcla_gpu_vsync says.
  const bool vsync = WantsSwapChainVsync();
  const auto refresh_now = std::chrono::steady_clock::now();
#if defined(__APPLE__)
  if (refresh_now >= metal_auto_refresh_poll_) {
    temporal_.SetMetalAutoRefresh(swap_chain_.native() ? swap_chain_.native()->getRefreshRate() : 0);
    metal_auto_refresh_poll_ = refresh_now + std::chrono::seconds(1);
  }
#endif
  if (!vsync) {
    SetPacingRefresh(0);
    pacing_refresh_poll_ = {};
    pacing_refresh_cache_.Reset();
    pacing_phase_mode_ = 0;
  } else if (refresh_now >= pacing_refresh_poll_) {
    const auto snapshot = ReadDisplayRefreshSnapshot(swap_chain_.window());
    const auto rate = pacing_refresh_cache_.Poll(snapshot, [&] {
      return ReadDisplayRefreshRate(swap_chain_.window());
    });
    const uint32_t hz = rate.numerator && rate.denominator
                            ? uint32_t((uint64_t(rate.numerator) + rate.denominator / 2) / rate.denominator) : 0;
    const int64_t nominal = RefreshPeriodFromRate(QpcFrequency(), rate.numerator, rate.denominator);
    if (!hz && !pacing_refresh_warning_) {
      REXLOG_WARN("[gpu] VSync refresh rate unavailable; frame pacing cannot align to refresh");
      pacing_refresh_warning_ = true;
    } else if (hz) {
      pacing_refresh_warning_ = false;
    }
    SetPacingRefresh(hz, nominal);
    pacing_refresh_poll_ = refresh_now + std::chrono::seconds(1);
  }
  swap_chain_.SetVsync(vsync);
  if (ActiveBackend() != Backend::kD3D12) swap_chain_.RefreshPresentTopology();
  if (!swap_chain_.sdr_transport()) UpdateHdr();
  UpdateDisplayAspect();

  // The SDK can forward a window event both directly and through ResizeSurface. Consume
  // the notifications together and use the latest size and mode once for this present.
  // and toggle HDR and vsync together, including with frame generation active.
  const uint8_t resize_requests = resize_requests_.exchange(0, std::memory_order_acq_rel);
  const bool rebuild_attempted = swap_chain_.NeedsRebuild();
  if (rebuild_attempted) {
    RebuildSwapChain();
  } else if (resize_requests && !swap_chain_.empty()) {
    const char* reason = "SDL pixel-size event and SDK surface resize";
    if (resize_requests == static_cast<uint8_t>(ResizeSource::kWindowEvent)) {
      reason = "SDL pixel-size event";
    } else if (resize_requests == static_cast<uint8_t>(ResizeSource::kSdkSurface)) {
      reason = "SDK surface resize";
    }
    REXLOG_INFO("[gpu] swap chain rebuild skipped: nothing changed ({})", reason);
  }
  if (swap_chain_.empty()) {
    // Minimised, or a rebuild the backend refused: nothing to present into.
    // The guest frame still runs (its targets and resolves feed later frames);
    // overlay uploads and deaths wait in the channel for the next frame.
    pacing_attempt.NoSurface();
    SubmitFrameWithoutPresent();
    ++skipped_;
    return;
  }
  if (!PrepareSdrTransportImage()) {
    SubmitFrameWithoutPresent();
    ++skipped_;
    return;
  }
  // Retail defaults to the topology fix. Only the unlocked debug menu can turn it off.
  const bool enabled = !larecomp::settings::debug_menu.Get() ||
                       larecomp::settings::mcla_gpu_cross_adapter_present.Get();
  const auto path = FrameGenerationWindowHidden() ? PresentPath::kVulkanTryAcquire
      : ChoosePresentPath(swap_chain_.present_topology(), {
      .d3d12 = ActiveBackend() == Backend::kD3D12,
      .enabled = enabled,
      .vsync = vsync,
      .present_wait = swap_chain_.present_wait_enabled(),
      .frame_generation = fg_.active() || dlssg_.active() || swap_chain_.using_xess_proxy(),
      .capture_frame = source == PresentSource::kGuest && present_tag_ != 0,
      .dxgi_nowait_test = present_nowait_,
      .xell_paced = present_xell_paced_ || latency::XellOwnsPacing(),
  });
  if (path != last_present_path_) {
    const char* name = path == PresentPath::kDxgiNowait ? "DXGI nowait"
                       : path == PresentPath::kVulkanTryAcquire ? "Vulkan zero-timeout acquire"
                       : path == PresentPath::kD3D12Xell ? "XeLL flip model" : "standard";
    REXLOG_INFO("[gpu] present path: {}", name);
    last_present_path_ = path;
  }
  if (path == PresentPath::kD3D12Xell) present_target_ = 0;
  if (fg_.active()) {
    if (swap_chain_.sdr_transport()) {
      UpdateHdr();
    }
    pacing_attempt.Done();
    ExecutePresentGenerated(source);
    return;
  }
  if (!dlssg_.active() && !swap_chain_.using_xess_proxy() &&
      !FrameGenerationWindowHidden() && path != PresentPath::kD3D12Xell) {
    // Streamline's pacer owns the chain's frame latency while DLSS frame generation runs (the
    // game's Reflex sleep paces the frames instead); the waitable object is not waited on.
    swap_chain_.WaitForPresentSlot();
  }
  uint32_t image = 0;
  auto acquired = swap_chain_.Acquire(frames_.acquire_semaphore(), &image, path);
  if (acquired == AcquireResult::kFailed) {
    // A failed acquire did not signal the semaphore. If this present already rebuilt the
    // buffers, leave the failure pending so the next present can recover them.
    if (!rebuild_attempted && RebuildSwapChain()) {
      // An acquire can lose the surface to a resize after the SDR image was prepared.
      if (!PrepareSdrTransportImage()) {
        SubmitFrameWithoutPresent();
        ++skipped_;
        return;
      }
      acquired = swap_chain_.Acquire(frames_.acquire_semaphore(), &image, path);
    }
    if (acquired == AcquireResult::kFailed) {
      device_.CheckLost("swap chain acquire");
      SubmitFrameWithoutPresent();
      ++skipped_;
      return;
    }
  }
  if (acquired == AcquireResult::kUnavailable) {
    //
    // The GPU still needs the guest's scene work. No acquire semaphore or present ID was issued.
    SubmitFrameWithoutPresent();
    latency::DetachRenderFrame();
    ReportDroppedPresents(present_drops_.OnPresent(PresentResult::kDropped, PresentDrops::Clock::now()));
    ++skipped_;
    return;
  }
  if (swap_chain_.sdr_transport()) {
    UpdateHdr();
  }
  if (dlssg_.active()) {
    // Streamline's fake swap chain image, which its frame generation may have left in GENERAL: the
    // present pass overwrites all of it, so the first barrier on it starts from UNDEFINED (Vulkan).
    backend::ForgetImageContents(swap_chain_.texture(image));
  }

  // The present record identifies the exact submission even if replay opened its list earlier.
  latency::MarkXell(xell.id, latency::FramePhase::kRenderSubmitStart);
  // Already open when the guest frame had scene records.
  plume::RenderCommandList* list = OpenFrameList();
  if (!list) {
    ++skipped_;
    return;
  }
  const uint32_t slot = frames_.slot();
  // Outside any render pass: the scene's last work (geometry promotions), then
  // the overlay's texture uploads.
  markers_.Pop(list, PerfMarkers::kPhase);  // Scene
  markers_.Push(list, "EndOfFrame", PerfMarkers::kPhase);
  scene_.EndFrame(list);
  markers_.Pop(list, PerfMarkers::kPhase);
  overlay_.Prepare(list, slot);
  RecordPresentPass(list, slot, image, source);
  swap_chain_.TagXessFrame(list, xess_inputs_, xell.id);

  plume::RenderCommandSemaphore* waits[] = {frames_.acquire_semaphore()};
  plume::RenderCommandSemaphore* signals[] = {swap_chain_.render_semaphore(image)};
  if (!frames_.Submit(waits, 1, signals, 1)) {
    // Device lost: the render semaphore will never be signalled, so presenting
    // would wait forever on Vulkan.
    AdvanceFrame();
    ++skipped_;
    return;
  }
  timing_.OnSubmitted(slot);
  pass_timing_.OnSubmitted(slot);
  occlusion_.OnSubmitted(slot);
  latency::OnRenderSubmitted();
  latency::MarkXell(xell.id, latency::FramePhase::kRenderSubmitEnd);

  // A scheduled guest frame (gpu.h SetNextPresentTarget) goes to the screen at
  // its time: submitted now, presented by the render thread loop when the time
  // comes (RunDeferred). Deferring the present lets this thread record the
  // next frame while the GPU executes this one. A swap that reaches the held
  // image still waits for the previous present to go out first.
  const int64_t ready_qpc = QpcNow();
  // The reducer's present markers name this frame whenever its present runs.
  const uint64_t latency_frame = latency::DetachRenderFrame();
  // When to present it (present_schedule.h): its time plus the lateness carried
  // from late frames before it; 0 = at once.
  // Streamline's pacer owns the presents while DLSS frame generation runs (SchedulesPresents).
  const int64_t phase = PacingRefreshPhase(ready_qpc);
  if (vsync && PacingRefresh()) {
    const uint8_t phase_mode = phase ? 2 : 1;
    if (phase_mode != pacing_phase_mode_) {
      if (phase) REXLOG_INFO("[pacing] VSync uses the measured display phase");
      else REXLOG_INFO("[pacing] VSync frame statistics unavailable; using interval pacing without refresh alignment");
      pacing_phase_mode_ = phase_mode;
    }
  }
  const int64_t refresh_period = phase ? PacingRefreshPeriod(ready_qpc) : 0;
  const int64_t due = source == PresentSource::kGuest && present_target_ != 0 && !dlssg_.active() &&
                              !swap_chain_.using_xess_proxy()
                          ? schedule_.Due(present_target_, ready_qpc, QpcFrequency(), refresh_period, PacingRefreshMode(),
                                          present_skipped_refresh_)
                          : 0;
  if (due != 0) {
    deferred_ = {true, image, present_target_, due, ready_qpc, guest_presents_ + 1,
                 present_update_seq_, latency_frame, std::exchange(xell.id, {}), path, prior_deadline_wait};
#if defined(LARECOMP_GPU_HAS_METAL)
    deferred_.metal_log = frames_.MetalLog(slot);
#endif
  } else {
    PresentNow(image, source, present_target_, 0, ready_qpc, guest_presents_ + 1,
               present_update_seq_, latency_frame, std::exchange(xell.id, {}), path, prior_deadline_wait
#if defined(LARECOMP_GPU_HAS_METAL)
               , frames_.MetalLog(slot)
#endif
               );
  }
  pacing_attempt.Done();
#if defined(LARECOMP_GPU_HAS_METAL)
  if (source != PresentSource::kGuest)
    metal_frame_log::FinishCpu(frames_.TakeMetalLog(slot), guest_frames_,
        std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN(),
        false, 0, 0, 0);
#endif
  capture_.OnPresented();
  AdvanceFrame();
  // The slot about to be recorded had its fence waited by Advance.
  upload_.ResetSlot(frames_.slot());
  // What its previous round counted for the guest's occlusion queries is readable now.
  occlusion_.SetSunVisibility(clouds_.SunGlareVisibility());
  occlusion_.OnSlotReady(frames_.slot());
  // Capture mode: in lock-step the take's readback of this frame is done before the present returns.
  capture_readback_.AfterAdvance();
  ++presented_;
  if (source == PresentSource::kGuest) {
    ++guest_presents_;
  } else {
    ++idle_presents_;
  }
  ReportFrameStats();
  overlay_host_->RequestPass();
  if (tail_open_ && source == PresentSource::kGuest) {
    tail_short_ = std::chrono::steady_clock::now() - tail_start_ <= kEarlyReleaseMaxTail;
  }
  tail_open_ = false;
}

bool Renderer::ApplyFrameGenerationSetting() {
  frame_generation_waits_for_xell_ = false;
  if (ShuttingDown() || device_.IsLost()) return false;
  using Provider = FrameGenerationProvider;
#if defined(LARECOMP_GPU_HAS_METAL)
  constexpr auto manual_provider = Provider::kMetalFx;
#else
  constexpr auto manual_provider = Provider::kFsr;
#endif
  const bool xess_active = swap_chain_.using_xess_proxy();
  const auto fsr = fg_.Poll(!dlssg_.active() && !xess_active);
  const auto dlss = dlssg_.Poll();
  const auto requested = ReadFrameGenerationProvider(larecomp::settings::mcla_gpu_frame_generation.Get());
  const bool xess_selected = requested == Provider::kXeSS;
  if (MayClearXessAttempt(xess_selected, xess_active)) {
    if (xess_proxy_failed_) ClearXessProxyFailure();
    xess_proxy_failed_ = false;
  }
  const auto xess = ChooseXessChange(xess_active, xess_selected, xess_proxy_failed_,
      mcla::display::WantedMode() == mcla::display::Mode::kExclusive,
      FrameGenerationWindowHidden(), swap_chain_.present_topology());
  const auto transition = ChooseFrameGenerationTransition(requested, !swap_chain_.empty(), {
      {manual_provider, fg_.active(), fsr},
      {Provider::kDlss, dlssg_.active(), dlss},
      {Provider::kXeSS, xess_active, xess},
  });
  if (transition.change == FrameGenerationChange::kOn &&
      WaitForXellBeforeGeneration(latency::XellEnabled(), latency::XellBlocksSchedule(), present_xell_paced_)) {
    frame_generation_waits_for_xell_ = true;
    return false;
  }
  if (transition.provider == manual_provider) return SwitchFrameGeneration(transition.change);
  if (transition.provider == Provider::kDlss) {
    return SwitchDlssFrameGeneration(transition.change, /*resize=*/false);
  }
  if (transition.provider == Provider::kXeSS) {
    if (transition.change == FrameGenerationChange::kOff && !DrainXellForChainChange()) return false;
    return SwitchXessProxy(transition.change == FrameGenerationChange::kOn);
  }
  return false;
}

bool Renderer::DrainXellForChainChange() {
  if (!swap_chain_.using_xess_proxy()) { xess_chain_drain_ = false; return true; }
  xess_chain_drain_ = true;
  if (!latency::XellProxyTeardownReady() || present_xell_paced_) return false;
  if (!swap_chain_.BeforeXessPresent({}, false)) {
    if (!device_.IsLost()) FailXessProxy(XessProxyFailure::kDrain);
    // No further present uses the failed proxy; the idle chain replacement
    // can retire it even when the SDK refused to disable generation.
    if (device_.IsLost()) return false;
  }
  xess_chain_drain_ = false;
  return true;
}

bool Renderer::SwitchXessProxy(bool on) {
  FlushDeferredPresent(/*wait=*/false);
  frames_.WaitIdle();
  if (device_.CheckLost("before changing the XeSS proxy")) return false;
  const bool vsync = larecomp::settings::mcla_gpu_vsync.Get();
  latency::SwapChainChange latency_change;
  if (on && !swap_chain_.InstallXessProxy(vsync)) {
    FailXessProxy(XessProxyFailure::kInstall);
    return false;
  }
  if (!on) swap_chain_.RecreateOn(nullptr, swap_chain_.output(), vsync);
  latency_change.Replaced(swap_chain_);
  if (device_.CheckLost("after changing the XeSS proxy")) return false;
  if (!swap_chain_.using_xess_proxy()) {
    if (on) FailXessProxy(XessProxyFailure::kRecreate);
    dlss::SwapChainRecreated();
  }
  if (!swap_chain_.empty()) AdoptSwapChain();
  return true;
}

void Renderer::FailXessProxy(XessProxyFailure failure) {
  xess_proxy_failed_ = true;
  ReportXessProxyFailure(failure, device_.IsLost());
}

//
//
//
//
bool Renderer::SwitchDlssFrameGeneration(DlssFrameGeneration::Change change, bool resize) {
  // A held present (deferred_) names a back buffer of the chain about to be made again: it goes
  // out first, at its time.
  FlushDeferredPresent(/*wait=*/true);
  using Clock = std::chrono::steady_clock;
  const bool on = change == DlssFrameGeneration::Change::kOn;
  const auto begin = Clock::now();
  if (on) {
    // The plugin is loaded before the chain is made through its proxy of the DXGI factory.
    switch (dlssg_.PrepareSwitchOn()) {
      case DlssFrameGeneration::Prepared::kWait:
        return false;  // Streamline is making a feature: asked again at the next frame boundary
      case DlssFrameGeneration::Prepared::kFailed:
        return false;  // logged; off for the session
      case DlssFrameGeneration::Prepared::kReady:
        break;
    }
  }
  REXLOG_INFO("[gpu] dlss frame generation: switching {}{} (the swap chain is made again{})",
              on ? "on" : "off", resize ? " for a change of the window" : "",
              on ? " as Streamline's own" : ", plain");
  const auto output = swap_chain_.output();
  bool ok = true;
  frames_.WaitIdle();
  if (device_.CheckLost("before DLSS frame generation swap chain switch")) return false;
  SwapChain::Recreated result;
  {
    // The latency reducer's calls that name the chain wait until the new one is in.
    latency::SwapChainChange latency_change;
    auto wrap_factory = on ? &dlss::UpgradeFactory : nullptr;
    if (on && ActiveBackend() == Backend::kD3D12 && larecomp::settings::debug_menu.Get() &&
        larecomp::settings::mcla_test_dlss_wrapper_refusal.Get()) {
      wrap_factory = +[](void**) {
        REXLOG_INFO("[gpu] dlss frame generation: the test declined factory wrapping");
        return false;
      };
    }
    swap_chain_.SetFactoryWrapper(wrap_factory);
    result = swap_chain_.RecreateOn(nullptr, output,
                                    on ? dlssg_.WantsVsync() : larecomp::settings::mcla_gpu_vsync.Get(),
                                    on ? std::function<void()>{}
                                       : std::function<void()>([this] { dlssg_.BeforePlainChain(); }));
    latency_change.Replaced(swap_chain_);
  }
  if (on && !FrameGenerationChainReady(result != SwapChain::Recreated::kLost,
                                       ActiveBackend() == Backend::kD3D12,
                                       swap_chain_.through_wrapper())) {
    // Streamline's proxy chain could not be made: the plain chain is made again, and frame
    // generation is off for the session.
    ok = false;
    latency::SwapChainChange latency_change;
    swap_chain_.SetFactoryWrapper(nullptr);
    result = swap_chain_.RecreateOn(nullptr, output, larecomp::settings::mcla_gpu_vsync.Get(),
                                    [this] { dlssg_.BeforePlainChain(); });
    latency_change.Replaced(swap_chain_);
  }
  if (!on || !ok) {
    dlss::SwapChainRecreated();  // the plain new chain is offered to Streamline's wrapper again
  }
  if (result == SwapChain::Recreated::kLost) {
    REXLOG_ERROR("[gpu] dlss frame generation: switching {} left the window without a swap chain; "
                 "trying again each second (nothing is presented meanwhile)",
                 on ? "on" : "off");
    swap_chain_lost_logged_ = true;
    swap_chain_retry_ = Clock::now();
    ok = false;
  } else if (UsesSdrTransport(output) && swap_chain_.output() != output) {
    AdoptSwapChain();
    hdr::SwitchDone(output, present_output_);
  }
  // A new chain has no metadata (UpdateHdr sends it before the next present), and its size is what the
  // render scale is measured against.
  hdr_metadata_sent_ = false;
  PublishWindowSize(swap_chain_.width(), swap_chain_.height());
  dlssg_.CompleteSwitch(change, ok, resize);
  REXLOG_INFO("[gpu] dlss frame generation: switched {} in {:.0f} ms", on ? "on" : "off",
              std::chrono::duration<double, std::milli>(Clock::now() - begin).count());
  return true;
}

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
bool Renderer::SwitchFrameGeneration(FrameGeneration::Change change) {
  using Clock = std::chrono::steady_clock;
  const bool on = change == FrameGeneration::Change::kOn;
  const auto begin = Clock::now();
  const auto begin_switch = [&] {
    FlushDeferredPresent(/*wait=*/true);
    REXLOG_INFO("[gpu] frame generation: switching {} (the swap chain is made again on the {} queue)",
                on ? "on" : "off", on ? "present" : "render");
  };
  // The swap chain on the other queue: nothing in flight may name the back buffers (on the render
  // queue by WaitIdle, on the present queue by the pacer's pause), and the latency reducer's calls
  // that name the chain wait until the new one is in.
  const auto output = swap_chain_.output();
  bool ok = true;
  {
    const FrameGeneration::PauseScope pause(fg_);
    if (!pause) return false;
    begin_switch();
    if (on && !fg_.PrepareSwitchOn(swap_chain_.format())) return false;
    frames_.WaitIdle();
    if (device_.CheckLost("before FSR frame generation swap chain switch")) return false;
    SwapChain::Recreated result;
    {
      latency::SwapChainChange latency_change;
      result = swap_chain_.RecreateOn(on ? fg_.present_queue() : nullptr, output,
                                      on ? fg_.WantsVsync() : larecomp::settings::mcla_gpu_vsync.Get());
      latency_change.Replaced(swap_chain_);
    }
    dlss::SwapChainRecreated();  // D3D12 with Streamline: the plain new chain is offered again
    if (result == SwapChain::Recreated::kLost && on) {
      // The present queue could not have it: the render queue's chain is made again, and frame
      // generation is off for the session.
      ok = false;
      latency::SwapChainChange latency_change;
      result = swap_chain_.RecreateOn(nullptr, output, larecomp::settings::mcla_gpu_vsync.Get());
      latency_change.Replaced(swap_chain_);
      dlss::SwapChainRecreated();
    }
    if (result == SwapChain::Recreated::kLost) {
      REXLOG_ERROR("[gpu] frame generation: switching {} left the window without a swap chain; "
                   "trying again each second (nothing is presented meanwhile)",
                   on ? "on" : "off");
      swap_chain_lost_logged_ = true;
      swap_chain_retry_ = Clock::now();
      ok = false;
    } else if (UsesSdrTransport(output) && swap_chain_.output() != output) {
      fg_.OnSwapChainChanged();
      AdoptSwapChain();
      hdr::SwitchDone(output, present_output_);
    }
  }
  // A new chain has no metadata (UpdateHdr sends it before the next present), and its size is what the
  // render scale is measured against.
  hdr_metadata_sent_ = false;
  PublishWindowSize(swap_chain_.width(), swap_chain_.height());
  fg_.CompleteSwitch(change, ok);
  REXLOG_INFO("[gpu] frame generation: switched {} in {:.0f} ms", on ? "on" : "off",
              std::chrono::duration<double, std::milli>(Clock::now() - begin).count());
  return true;
}

void Renderer::BeginPresentTarget(plume::RenderCommandList& list, plume::RenderTexture* target,
                                  plume::RenderFramebuffer* framebuffer) {
  if (swap_chain_.sdr_transport()) {
    target = sdr_transport_image_.texture.get();
    framebuffer = sdr_transport_image_.framebuffer.get();
  }
  list.barriers(plume::RenderBarrierStage::GRAPHICS,
                 plume::RenderTextureBarrier(target, plume::RenderTextureLayout::COLOR_WRITE));
  list.setFramebuffer(framebuffer);
  list.clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 1.0f));
}

void Renderer::EndPresentTarget(plume::RenderCommandList& list, plume::RenderTexture* target,
                                plume::RenderFramebuffer* framebuffer) {
  list.setFramebuffer(nullptr);
  if (!swap_chain_.sdr_transport()) {
    return;
  }
  // CHECK: on Windows Vulkan, validate the BGRA8 intermediate and the RGB10A2 target across a
  // resize and with the real/generated frame paths. Both draws run on the render queue.
  const plume::RenderTextureBarrier barriers[] = {
      {sdr_transport_image_.texture.get(), plume::RenderTextureLayout::SHADER_READ},
      {target, plume::RenderTextureLayout::COLOR_WRITE},
  };
  list.barriers(plume::RenderBarrierStage::GRAPHICS, barriers, 2);
  list.setFramebuffer(framebuffer);
  present_.DrawSdrTransport(list, sdr_transport_image_, swap_chain_.output(), sdr_transport_white_);
  list.setFramebuffer(nullptr);
}

void Renderer::DrawPresentInto(plume::RenderCommandList* list, uint32_t slot, HostImage& target,
                               uint32_t width, uint32_t height) {
  BeginPresentTarget(*list, target.texture.get(), target.framebuffer.get());
  present_.Draw(list, width, height);
  overlay_draws_ += overlay_.Draw(list, slot, width, height);
  EndPresentTarget(*list, target.texture.get(), target.framebuffer.get());
  // The pacer's copy pass reads it next (on the present queue, after a CPU wait for the frame).
  list->barriers(plume::RenderBarrierStage::GRAPHICS,
                 plume::RenderTextureBarrier(target.texture.get(),
                                             plume::RenderTextureLayout::SHADER_READ));
  target.layout = plume::RenderTextureLayout::SHADER_READ;
}

bool Renderer::RecordGeneratedPresent(plume::RenderCommandList* list, uint32_t slot,
                                      const FrameGeneration::Pair& pair, PresentSource source) {
  const uint32_t width = swap_chain_.width();
  const uint32_t height = swap_chain_.height();
  pass_timing_.Mark(list, "present");
  markers_.Push(list, "Present", PerfMarkers::kPhase);
  // The real frame, as ever, into the pair's real image: the front buffer through the display's
  // table, FSR1, the overlay.
  present_.Prepare(list, slot, width, height);
  if (source == PresentSource::kGuest && !swap_chain_.hdr()) {
    flicker_probe_.Record(list, present_, guest_presents_ + 1);
  }
  ReleaseGuest();
  FrameGeneration::GenerateArgs args = GeneratedPresentArgs(edram_);
  const bool have_front = present_.front_key(&args.front) && present_.source_ready();
  args.guest_frame = source == PresentSource::kGuest && have_front;
  args.front_width = present_.source_width();
  args.front_height = present_.source_height();
  args.window_width = width;
  args.window_height = height;
  timing_.Mark(list, slot, GpuTiming::kOverlayBegin);
  DrawPresentInto(list, slot, *pair.real, width, height);
  timing_.Mark(list, slot, GpuTiming::kOverlayEnd);
  // The generated frame, when this frame can be generated: the same present path over the generated
  // scene with this frame's UI on it, into the pair's other image.
  bool has_generated = false;
  const FrameGeneration::Generated generated = fg_.Generate(list, args);
  if (generated.image) {
    present_.PrepareImage(list, width, height, *generated.image, generated.float_scene);
    if (present_.source_ready()) {
      DrawPresentInto(list, slot, *pair.generated, width, height);
      has_generated = true;
    }
  }
  markers_.Pop(list, PerfMarkers::kPhase);  // Present
  markers_.PopAll(list);                    // Frame
  timing_.Mark(list, slot, GpuTiming::kFrameEnd);
  pass_timing_.CompleteFrame(list, slot);
  return has_generated;
}

void Renderer::ExecutePresentGenerated(PresentSource source) {
  // ExecutePresent's second half with frame generation running: the swap chain is the pacer's, so
  // nothing is acquired or presented here; a slot of present images is taken (waiting for the pacer
  // when it is a frame behind), the frame is painted into it and the pair is handed over.
  PresentPacingAttempt pacing_attempt(g_guest_presenting, source == PresentSource::kGuest);
  FrameGeneration::Pair pair;
  if (!fg_.AcquireSlot(swap_chain_.width(), swap_chain_.height(), swap_chain_.format(),
                       edram_.resolution_scale().Edge(kAssumedScreenWidth),
                       edram_.resolution_scale().Edge(kAssumedScreenHeight), &pair)) {
    // No free slot in time (the pacer is stalled), or no image: this frame is not shown.
    SubmitFrameWithoutPresent();
    ++skipped_;
    return;
  }
  // Already open when the guest frame had scene records.
  plume::RenderCommandList* list = OpenFrameList();
  if (!list) {
    fg_.ReturnSlot(pair);
    ++skipped_;
    return;
  }
  const uint32_t slot = frames_.slot();
#if defined(LARECOMP_GPU_HAS_METAL)
  pair.metal_log = frames_.MetalLog(slot);
#endif
  markers_.Pop(list, PerfMarkers::kPhase);  // Scene
  markers_.Push(list, "EndOfFrame", PerfMarkers::kPhase);
  scene_.EndFrame(list);
  markers_.Pop(list, PerfMarkers::kPhase);
  overlay_.Prepare(list, slot);
  const bool has_generated = RecordGeneratedPresent(list, slot, pair, source);
  fg_.WaitForCopies();

  if (!frames_.Submit(nullptr, 0, nullptr, 0)) {
    fg_.ReturnSlot(pair);
    AdvanceFrame();
    ++skipped_;
    return;
  }
  timing_.OnSubmitted(slot);
  pass_timing_.OnSubmitted(slot);
  occlusion_.OnSubmitted(slot);
  latency::OnRenderSubmitted();
  // The present markers are the pacer's: it names the frame around the real image's present.
  const uint64_t latency_frame = latency::DetachRenderFrame();
  if (!fg_.Submit(pair, has_generated, latency_frame, source == PresentSource::kGuest)) {
    AdvanceFrame();
    ++skipped_;
    return;
  }
  pacing_attempt.Done();
#if defined(LARECOMP_GPU_HAS_METAL)
  if (source != PresentSource::kGuest)
    metal_frame_log::FinishCpu(frames_.TakeMetalLog(slot), guest_frames_,
        std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN(),
        false, 0, 0, 0);
#endif
  capture_.OnPresented();
  AdvanceFrame();
  // The slot about to be recorded had its fence waited by Advance.
  upload_.ResetSlot(frames_.slot());
  occlusion_.SetSunVisibility(clouds_.SunGlareVisibility());
  occlusion_.OnSlotReady(frames_.slot());
  ++presented_;
  if (source == PresentSource::kGuest) {
    ++guest_presents_;
  } else {
    ++idle_presents_;
  }
  ReportFrameStats();
  overlay_host_->RequestPass();
  if (tail_open_ && source == PresentSource::kGuest) {
    tail_short_ = std::chrono::steady_clock::now() - tail_start_ <= kEarlyReleaseMaxTail;
  }
  tail_open_ = false;
}

void Renderer::ReleaseGuest() {
  // From here the present reads no guest memory: the scene's end-of-frame work, the
  // front buffer's texture (present_.Prepare) and the gamma table are done; what follows
  // draws from the GPU's copies, submits and presents.
  tail_start_ = std::chrono::steady_clock::now();
  tail_open_ = true;
  if (release_sequence_ == 0 || !release_early_ || (!tail_short_ && !check_release_) ||
      larecomp::settings::mcla_gpu_vsync.Get()) {
    return;
  }
  thread_.stream().MarkExecuted(release_sequence_);
  release_sequence_ = 0;
  ++early_releases_;
  if (check_release_) {
    // From here to the end of the present, a read of guest memory is a bug of the release.
    GuestMemory::MarkReleased(true);
  }
}

void Renderer::RecordPresentPass(plume::RenderCommandList* list, uint32_t slot, uint32_t image,
                                 PresentSource source) {
  // Outside the back buffer's pass: the front buffer's texture (an upload when
  // it comes from memory), the gamma table and FSR1's passes
  // before the back buffer's.
  pass_timing_.Mark(list, "present");
  markers_.Push(list, "Present", PerfMarkers::kPhase);
  present_.Prepare(list, slot, swap_chain_.width(), swap_chain_.height());
  if (source == PresentSource::kGuest && !swap_chain_.hdr()) {
    // An idle present repeats the last frame. The probe records the 8-bit SDR source.
    flicker_probe_.Record(list, present_, guest_presents_ + 1);
  }
  plume::RenderTexture* back = swap_chain_.texture(image);
  plume::RenderTexture* sdr_transport =
      swap_chain_.sdr_transport() ? sdr_transport_image_.texture.get() : nullptr;
  capture_readback_.Record(list, present_, gbuffer_, layers_, back, sdr_transport,
                           swap_chain_.format(), swap_chain_.width(), swap_chain_.height(),
                           swap_chain_.transfer_source());  // a no-op unless tagged
  ReleaseGuest();
  auto* framebuffer = swap_chain_.framebuffer(image);
  BeginPresentTarget(*list, back, framebuffer);
  present_.Draw(list, swap_chain_.width(), swap_chain_.height());
  markers_.Pop(list, PerfMarkers::kPhase);  // Present
  timing_.Mark(list, slot, GpuTiming::kOverlayBegin);
  pass_timing_.Mark(list, "overlay");
  markers_.Push(list, "Overlay", PerfMarkers::kPhase);
  const auto overlay_draws = overlay_.Draw(list, slot, swap_chain_.width(), swap_chain_.height());
  overlay_draws_ += overlay_draws;
  markers_.Pop(list, PerfMarkers::kPhase);
  timing_.Mark(list, slot, GpuTiming::kOverlayEnd);
  EndPresentTarget(*list, back, framebuffer);
  capture_readback_.RecordFinalOverlay(list);
  list->barriers(plume::RenderBarrierStage::GRAPHICS,
                 plume::RenderTextureBarrier(back, plume::RenderTextureLayout::PRESENT));
  if (dlssg_.active()) {
    // DLSS frame generation: what the plugin is given with the back buffer (the picture without the
    // UI, the UI, the depth and the vectors) and its options for this frame; the present pass's own
    // state (the front buffer it bound) is read first, the passes below overwrite it.
    DlssFrameGeneration::FrameArgs args;
    const bool have_front = present_.front_key(&args.front) && present_.source_ready();
    args.guest_frame = source == PresentSource::kGuest && have_front;
    args.front_width = present_.source_width();
    args.front_height = present_.source_height();
    args.window_width = swap_chain_.width();
    args.window_height = swap_chain_.height();
    args.back_buffers = swap_chain_.image_count();
    args.hdr = swap_chain_.hdr();
    if (swap_chain_.sdr_transport()) {
      args.sdr_transport_image = &sdr_transport_image_;
      args.sdr_transport_output = swap_chain_.output();
      args.sdr_transport_white = sdr_transport_white_;
    }
    dlssg_.Record(list, args);
  }
  if (swap_chain_.using_xess_proxy()) {
    // The back buffer can show diagnostic views which the separated layers lack. Our overlay is drawn into the UI layer too.
    using Skip = XessFrameInputs::SkipReason;
    if (source != PresentSource::kGuest) xess_inputs_.Skip(Skip::kIdle);
    else if (present_tag_) xess_inputs_.Skip(Skip::kCapture);
    else if (larecomp::settings::mcla_gpu_hdr_layers_view.Get() ||
             larecomp::settings::mcla_gpu_hdr_test_pattern.Get()) xess_inputs_.Skip(Skip::kDebugView);
    else {
      std::function<void()> over_ui;
      if (overlay_draws) over_ui = [&] { overlay_.Draw(list, slot, swap_chain_.width(), swap_chain_.height()); };
      xess_inputs_.Record(list, frames_, passes_, layers_, present_, temporal_,
                          {swap_chain_.width(), swap_chain_.height()}, swap_chain_.format(), swap_chain_.hdr(), over_ui);
      xess_inputs_.DumpIfRequested(list, device_, frames_);
    }
  }
  markers_.PopAll(list);  // Frame
  timing_.Mark(list, slot, GpuTiming::kFrameEnd);
  pass_timing_.CompleteFrame(list, slot);
}

void Renderer::ReportCityCensus() {
  // Combine the ray tracing census fragments. Each starts with a semicolon and a space, or is empty if that subsystem has
  // nothing to report, for example when the city pack is closed or no consumer needs a scene.
  //
  constexpr uint64_t kCityCensusPresents = 600;  // as car_selfrefl.cpp's kCensusFrames
  if (presented_ % kCityCensusPresents != 0) {
    return;
  }
  const std::string text = city_rt_.CensusText() + city_shadow_.CensusText() + rt_scene_.CensusText() + rt_world_.CensusText() + ssr_.RtCensusText() + gi_update_.CensusText() + gi_pixel_.CensusText() + rt_lights_.CensusText();
  if (!text.empty()) {
    REXLOG_INFO("[city rt] census of present {}{}", presented_, text);
  }
}

void Renderer::ReportFrameStats() {
  ReportCityCensus();
  // The pass timing window has its own length (mcla_gpu_pass_timing_frames): a slow GPU can
  // take minutes to present 3600 frames.
  const uint64_t pass_window =
      static_cast<uint64_t>(std::clamp(larecomp::settings::mcla_gpu_pass_timing_frames.Get(), 60, 3600));
  const bool pass_summary = pass_timing_.enabled() && presented_ % pass_window == 0;
  // Once a minute at 60 fps: enough to see VRAM creep or a frame ring that
  // stops reclaiming, without a line per frame.
  if (presented_ % 3600 != 0) {
    if (pass_summary) {
      REXLOG_INFO("[gpu] {}", pass_timing_.TakeSummary());
    }
    return;
  }
  const auto vram = device_.QueryVideoMemory();
  // What the renderer itself holds, by kind: where the VRAM goes (the budget trim releases the first
  // four when memory runs short, vram_budget.cpp; the frame layers give theirs back after
  // FrameLayers::kReleaseAfterFrames guest frames without layers).
  const auto mib = [](uint64_t bytes) { return std::to_string((bytes + (1u << 19)) >> 20); };
  const std::string held = " (held: textures " + mib(textures_.HeldBytes()) + ", resolve products " +
                           mib(resolve_.HeldBytes()) + ", EDRAM targets " + mib(edram_.HeldBytes()) +
                           ", resolve memory " + mib(resolve_memory_.HeldBytes()) +
                           (layers_.active() ? ", frame layers " + mib(layers_.HeldBytes() +
                                                                      hdr_scene_.HeldBytes() +
                                                                      hdr_tone_.HeldBytes())
                                             : std::string()) +
                           ", ambient occlusion " + mib(ao_.HeldBytes()) +
                           ", sun shafts " + mib(shafts_.HeldBytes()) +
                           (volumetrics_.HeldBytes() != 0 ? ", volumetric light " + mib(volumetrics_.HeldBytes()) : std::string()) +
                           (gbuffer_.HeldBytes() != 0 ? ", G-buffer " + mib(gbuffer_.HeldBytes()) : std::string()) +
                           (screen_.HeldBytes() != 0 ? ", screen products " + mib(screen_.HeldBytes()) : std::string()) +
                           (ssr_.HeldBytes() != 0 ? ", screen-space reflections " + mib(ssr_.HeldBytes()) : std::string()) +
                           (vpl_.HeldBytes() != 0 ? ", light bounce " + mib(vpl_.HeldBytes()) : std::string()) +
                           (gi_apply_.HeldBytes() != 0 ? ", ray traced bounce light's apply " + mib(gi_apply_.HeldBytes()) : std::string()) +
                           (gi_field_.HeldBytes() != 0 ? ", probe field " + mib(gi_field_.HeldBytes()) : std::string()) +
                           (rayregen::Current().context_bytes != 0 ? ", AMD FSR Ray Regeneration's context " + mib(rayregen::Current().context_bytes) : std::string()) +
                           (car_refl_.HeldBytes() != 0 ? ", car self-reflection " + mib(car_refl_.HeldBytes())
                                                       : std::string()) +
                           (car_shadow_.HeldBytes() != 0 ? ", car shadow map " + mib(car_shadow_.HeldBytes())
                                                         : std::string()) +
                           (mirror_view_.HeldBytes() != 0 ? ", mirror view " + mib(mirror_view_.HeldBytes()) : std::string()) +
                           (local_shadow_.HeldBytes() != 0 ? ", headlight shadow atlas " + mib(local_shadow_.HeldBytes())
                                                           : std::string()) +
                           (car_rt_.HeldBytes() != 0 ? ", car ray tracing " + mib(car_rt_.HeldBytes())
                                                     : std::string()) +
                           // City ray-tracing structures, scratch and traced shadow image.
                           (city_rt_.HeldBytes() + city_shadow_.HeldBytes() != 0
                                ? ", city ray tracing " + mib(city_rt_.HeldBytes() + city_shadow_.HeldBytes())
                                : std::string()) +
                           // the hit data's pool, the tables and the material table
                           (city_hit_.HeldBytes() - city_hit_.texture_set().HeldBytes() != 0 ? ", city hit data " + mib(city_hit_.HeldBytes() - city_hit_.texture_set().HeldBytes())
                                                                                               : std::string()) +
                           // the resident city textures, as the allocator counts them (city_texture_rules.h AllocationBytes; the census line "[city tex]" has the rest)
                           (city_hit_.texture_set().HeldBytes() != 0 ? ", city textures " + mib(city_hit_.texture_set().HeldBytes()) : std::string()) +
                           (fg_.active() ? ", frame generation " + mib(fg_.HeldBytes())
                                         : std::string()) +
                           (dlssg_.active() ? ", DLSS frame generation " + mib(dlssg_.HeldBytes())
                                            : std::string()) +
                           ", upscaler (output, depth, vectors, its own context) " +
                           mib(temporal_.HeldBytes()) + " MiB)";
  const std::string vram_text =
      (vram.budget ? std::to_string(vram.used >> 20) + " of " + std::to_string(vram.budget >> 20) +
                         " MiB"
                   : std::string("not reported")) +
      held;
  CommandStream& stream = thread_.stream();
  const uint64_t fence_waits = g_fence_waits.exchange(0, std::memory_order_relaxed);
  const uint64_t fence_wait_ns = g_fence_wait_ns.exchange(0, std::memory_order_relaxed);
  const uint64_t locks = g_guest_locks.exchange(0, std::memory_order_relaxed);
  const uint64_t locks_on_destinations =
      g_guest_locks_on_destinations.exchange(0, std::memory_order_relaxed);
  REXLOG_INFO(
      "[gpu] {} presents ({} guest, {} idle), {} skipped | {} | overlay {} draws, {} textures | "
      "bindless {} of {}, samplers {} | upload {} chunks | {} batch flushes | {} retired pending "
      "| VRAM {} | {}x{} | records: {} draws, {} clears, {} resolves, {}/{} tiling, {} fences "
      "(last {}), {} locks | guest locks {} ({} on resolve destinations) | guest fence waits {} "
      "({:.1f} ms) | stream {} MiB total, {} consumer wakes, {} producer waits",
      presented_, guest_presents_, idle_presents_, skipped_, timing_.TakeSummary(),
      overlay_draws_, overlay_.texture_count(), heap_.textures_in_use(),
      kBindlessTextureCount - kFirstAllocatableTextureSlot, heap_.samplers_in_use(),
      upload_.chunk_count(), frames_.TakeBatchFlushes(), frames_.retired_count(), vram_text,
      swap_chain_.width(), swap_chain_.height(),
      records_[size_t(RecordType::kDraw)], records_[size_t(RecordType::kClear)],
      records_[size_t(RecordType::kResolve)], records_[size_t(RecordType::kTilingBegin)],
      records_[size_t(RecordType::kTilingEnd)], records_[size_t(RecordType::kFence)],
      last_fence_.load(std::memory_order_relaxed), records_[size_t(RecordType::kLock)], locks,
      locks_on_destinations, fence_waits, double(fence_wait_ns) / 1e6,
      stream.bytes_written() >> 20, stream.consumer_wakes(), stream.producer_waits());
  REXLOG_INFO("[gpu] {}", present_.TakeSummary());
  if (const std::string schedule = schedule_.TakeSummary(); !schedule.empty()) {
    REXLOG_INFO("[gpu] {}", schedule);
  }
  if (fg_.active()) {
    REXLOG_INFO("[gpu] {}", fg_.TakeSummary());
  }
  if (dlssg_.active()) {
    REXLOG_INFO("[gpu] {}", dlssg_.TakeSummary());
  }
  xess_inputs_.LogSummary();
  REXLOG_INFO("[gpu] {}", post_.TakeSummary());
  if (layers_.active()) {
    REXLOG_INFO("[gpu] {}", layers_.TakeSummary());
    REXLOG_INFO("[gpu] {}", hdr_scene_.TakeSummary());
    if (hdr_tone_.active()) {
      REXLOG_INFO("[gpu] {}", hdr_tone_.TakeSummary());
    }
  }
  if (flicker_probe_.enabled()) {
    REXLOG_INFO("[gpu] {}", flicker_probe_.TakeSummary());
  }
  if (pass_summary) {
    REXLOG_INFO("[gpu] {}", pass_timing_.TakeSummary());
  }
  overlay_draws_ = 0;
  for (uint64_t& count : records_) {
    count = 0;
  }
}

// For DeviceWasLost (gpu.h), which outlives the renderer.
std::atomic<bool> g_device_was_lost{false};

void Renderer::ReportDeviceLost() {
  if (device_lost_reported_ || !device_.IsLost()) {
    return;
  }
  device_lost_reported_ = true;
  g_device_was_lost.store(true, std::memory_order_release);
  latency::StopXellFrames();
  // What the renderer does about it is what it already did on D3D12: nothing more is submitted or
  // presented (Device::IsLost stops every creation, submit and wait), the guest runs on.
  std::vector<std::string> lines;
  lines.push_back(std::format(
      "device lost: no more work is issued and nothing more is presented (the game runs on "
      "without a picture; it has to be restarted) | {} presents ({} guest, {} idle), {} skipped, "
      "device frame {}",
      presented_, guest_presents_, idle_presents_, skipped_, device_.frame()));
  const std::vector<PassTiming::RecordedFrame> frames = pass_timing_.RecordedFrames();
  if (frames.empty()) {
    lines.emplace_back("device lost: no recorded passes in flight");
  } else {
    lines.emplace_back("device lost: CPU-recorded pass trail for frames in flight");
  }
  for (const PassTiming::RecordedFrame& frame : frames) {
#if defined(LARECOMP_GPU_HAS_D3D12)
    // Only the render thread can safely consult the recorded pass labels.
    if (ActiveBackend() == Backend::kD3D12 && device_.crash_diagnostics() && !frame.open &&
        frames_.single_list(frame.slot)) {
      backend::d3d12::AppendDredPasses(device_.device(), frame.slot, frame.labels, lines);
    }
#endif
    lines.push_back(std::format("device lost: frame in slot {} ({}), {} passes: {}", frame.slot,
                                frame.open ? "being recorded" : "submitted", frame.labels.size(),
                                device_fault::FormatLabelTrail(frame.labels, 12)));
  }
  // CHECK: on a driver reset, the Vulkan fault data and this trail appear in both files.
  device_.AppendLossReport(lines);
}

// ---------------------------------------------------------------------------
// Module entry points (gpu.h)
// ---------------------------------------------------------------------------

namespace {

// Never destroyed: a guest thread that loaded the pointer just before Shutdown
// can still call into it, a render thread that missed the stop deadline still
// runs inside it, and every entry point is a no-op once shut down. The process
// ends in _Exit right after (LarecompApp::OnShutdown).
Renderer* g_renderer = nullptr;
std::atomic<Renderer*> g_active{nullptr};
// Same lifetime as g_renderer: a guest thread inside a capture when Shutdown
// runs finishes on the stopped stream.
GuestCapture* g_capture = nullptr;
std::atomic<GuestCapture*> g_capture_active{nullptr};
// The render thread writes the guest's retired fence: from the
// startup hand-over until Shutdown gives the write back to the vblank thread.
std::atomic<bool> g_holds_retired_fence{false};

// UI thread. Made by Startup, shared with the renderer; Shutdown switches the host off.
std::shared_ptr<OverlayChannel>& g_overlay_channel = larecomp::Leak<std::shared_ptr<OverlayChannel>>();
std::shared_ptr<OverlayHost>& g_overlay_host = larecomp::Leak<std::shared_ptr<OverlayHost>>();
// What graphics_backend asks this renderer for (RequestedBackend), decided with
// Enabled().
Backend g_requested_backend = kDefaultBackend;
// Set only when "auto" chose Vulkan: the GPU that choice was made on, which the Vulkan device is
// created on. Empty otherwise.
std::string& g_auto_adapter = larecomp::Leak<std::string>();
// Whether graphics_backend was "auto" (the player chose no API), decided with
// g_requested_backend.
bool g_graphics_backend_auto = false;

// The SDK's graphics_backend -- the cvar that also picks the
// emulated GPU's backend -- as a backend this build has.
Backend RequestedBackend() {
  if (!larecomp::cvar::GetFlagInfo("graphics_backend")) {
    g_graphics_backend_auto = true;  // no API asked for: the default runs, as "auto" would
    REXLOG_INFO("[gpu] this SDK has no graphics_backend cvar; {} runs",
                BackendName(kDefaultBackend));
    return kDefaultBackend;
  }
  const std::string text = larecomp::cvar::GetFlagByName("graphics_backend");
  g_graphics_backend_auto = text == "auto";
  const auto choice = ChooseBackend(text, kCompiledBackends);
  Backend backend = choice.selected;
  if (!choice.known) {
    REXLOG_ERROR("[gpu] graphics_backend = \"{}\" is not auto, d3d12 or vulkan; {} runs", text,
                 BackendName(backend));
  } else if (!choice.available) {
    REXLOG_ERROR("[gpu] graphics_backend = \"{}\", but this build has no {}; {} runs", text,
                 BackendName(choice.requested), BackendName(kDefaultBackend));
    backend = kDefaultBackend;
  } else if (text == "auto") {
    backend = ChooseAutoBackend(larecomp::settings::mcla_gpu_adapter.Get(), g_auto_adapter);
  }
  return backend;
}

static_assert(mcla::native_gfx::nocp::kDriverName == kLarecompDriverName,
              "renderer_choice.h and the driver of nocp_driver.h name the same driver");

// Which renderer runs is the SDK's gpu.driver (renderer_choice.h has the rule, and why the old mcla_gpu is not asked).
bool ResolveEnabled(const std::string& driver) {
  if (RendererChoiceOf(driver) != RendererChoice::kLarecomp) {
    REXLOG_INFO("[gpu] gpu.driver = {}: the SDK's Xenia GPU renders (the compatibility renderer); the Plume renderer stays off. "
                "The native renderer is back with gpu.driver = larecomp in larecomp.toml, or with the DEBUG menu's RENDERER row",
                driver);
    return false;
  }
  const char* missing = nullptr;
  if (larecomp::settings::mcla_native_gfx.Get()) {
    missing = "mcla_native_gfx = false (the legacy runtime would present into the same window)";
  }
  // No user_name is fine: the SDK's first-launch profile dialog is drawn by the
  // overlay drawer and presented by the idle tick before the guest exists
  // (tested on a scratch config).
  if (missing) {
    REXLOG_ERROR("[gpu] gpu.driver = {} but the Plume renderer needs {}; it stays off", driver, missing);
    return false;
  }
  g_requested_backend = RequestedBackend();
  REXLOG_INFO("[gpu] gpu.driver = {}: the Plume renderer ({}) owns presentation", driver,
              BackendName(g_requested_backend));
  return true;
}

}  // namespace

bool Enabled() {
  // -1: not decided. Decided on the first call that finds gpu.driver, and fixed for the process; the answer is read at the rate of
  // the guest's hooks, so the settled path is one load.
  static std::atomic<int> state{-1};
  if (const int known = state.load(std::memory_order_acquire); known >= 0) {
    return known == 1;
  }
  static std::mutex decide;
  std::lock_guard lock(decide);
  if (const int known = state.load(std::memory_order_relaxed); known >= 0) {
    return known == 1;
  }
  const std::string driver = larecomp::cvar::GetFlagByName("gpu.driver");
  if (RendererChoiceOf(driver) == RendererChoice::kNotSet) {
    return false;  // asked before the settings exist (not a decision: ask again later)
  }
  const bool enabled = ResolveEnabled(driver);
  state.store(enabled ? 1 : 0, std::memory_order_release);
  return enabled;
}

Device::Options PlannedDeviceOptions(const Backend* forced) {
  Device::Options options;
  options.preferred_adapter = larecomp::settings::mcla_gpu_adapter.Get();
  if (options.preferred_adapter.empty() && (!forced || *forced == g_requested_backend)) {
    // "auto" chose Vulkan for one GPU: render on it, not on the one Plume's Vulkan rule takes.
    options.preferred_adapter = g_auto_adapter;
  }
  options.debug_layer = larecomp::settings::mcla_gpu_debug_layer.Get();
  options.backend = forced ? *forced : g_requested_backend;
  return options;
}

std::vector<std::filesystem::path> ShaderPackSearchFolders() {
  return ShaderStore::SearchFolders(g_shader_pack_folder);
}

// MF: use the live device's identity and caps without opening a second device.
const Device* MachineFactsDevice() {
  const Renderer* renderer = g_active.load(std::memory_order_acquire);
  return renderer ? &renderer->device() : nullptr;
}

namespace {

#if defined(_WIN32)
constexpr bool kFallbackWindows = true;
#else
constexpr bool kFallbackWindows = false;
#endif

// Whether the player took the failure box's offer (StartupChoseCompatibilityRenderer). Set once, on the UI thread, before Startup returns.
std::atomic<bool> g_compatibility_chosen{false};
std::atomic<bool> g_refuse_without_asking{false};

// The box for a native renderer that could not start: what each graphics API said, why the game needs what it needs, and one plain way on
// (renderer_fallback.h): a button that starts the game with the compatibility renderer, or, where a button cannot do it (a launch option
// sets gpu.driver and beats larecomp.toml; the box with buttons cannot be shown), the line to use instead. True when the player pressed
// the button.
bool ShowRefusalBox(rex::ui::IUISystem& ui, const std::string& refusals) {
  if (g_refuse_without_asking.load(std::memory_order_acquire)) {
    // A PC with no usable card goes back too: the compatibility renderer's own start says so (LarecompApp::OnConfigure).
    REXLOG_ERROR("[gpu] the try of the normal renderer after an update was refused: {}", refusals);
    return true;
  }
#if defined(__APPLE__)
  (void)ui;
  REXLOG_ERROR("[gpu] Metal renderer could not start: {}", refusals);
  return false;
#else
  // No card either renderer could use: say so, and do not offer a second renderer that would fail the same way.
  if (const support::Facts facts = support::Probe(); support::NothingCanRunTheGame(facts)) {
    const std::string text = support::NoGraphicsText(facts.card);
    REXLOG_ERROR("[gpu] {} ({})", text, refusals);
    if (const char* quiet = std::getenv(larecomp::crash::kNoDialogEnv); quiet && *quiet) return false;
    rex::ShowMessageBox(rex::MessageType::kError, text);
    return false;
  }
  namespace fb = fallback;
  const larecomp::cvar::Source source = larecomp::cvar::GetFlagSource("gpu.driver");
  const bool launch_sets_driver =
      source == larecomp::cvar::Source::kCommandLine || source == larecomp::cvar::Source::kEnvironment;
  const fb::Way way = fb::WayFor(launch_sets_driver, true);
  if (way == fb::Way::kButton) {
    // The first button is the default (Enter), the last the escape (Esc, the X). Windows: LARecomp's own box (choice_box.h), which
    // sizes each button from its label and puts the action first; the SDK's box cut the long label and put it last.
    fb::TwoButtonBox own;
    own.icon = fb::BoxIcon::kError;
    own.title = "LARecomp";
    own.body = fb::RefusalText(refusals, way, kFallbackWindows);
    own.action = std::string(fb::kButtonText);
    own.way_out = "Close";
    REXLOG_ERROR("{}: {}", own.title, own.body);
    if (const std::optional<int> picked = fb::ShowTwoButtonBox(own)) {
      REXLOG_INFO("[gpu] the box with the compatibility renderer button: {}", *picked == 0 ? own.action : own.way_out);
      return *picked == 0;
    }
    rex::ui::ChoiceConfig box;  // no box of ours here (not Windows, or it could not be built): the SDK's
    box.type = rex::MessageType::kError;
    box.title = own.title;
    box.body = own.body;
    box.buttons = {own.action, own.way_out};  // the first is the default, the last the escape
    const auto answer = ui.ShowChoice(box);
    if (answer) {
      return *answer == 0;
    }
    REXLOG_WARN("[gpu] the box with the compatibility renderer button could not be shown ({})", answer.error().message);
  }
  // No button: the same box, with the line to use (or the option to give) in its text.
  const fb::Way plain = way == fb::Way::kButton ? fb::Way::kLine : way;
  rex::ShowMessageBox(rex::MessageType::kError, fb::RefusalText(refusals, plain, kFallbackWindows));
  return false;
#endif
}

}  // namespace

bool StartupChoseCompatibilityRenderer() { return g_compatibility_chosen.load(std::memory_order_acquire); }
void RefuseWithoutAsking() { g_refuse_without_asking.store(true, std::memory_order_release); }
bool DeviceWasLost() { return g_device_was_lost.load(std::memory_order_acquire); }

bool Startup(rex::ui::IUISystem& ui, const rex::NativeWindow& window) {
  if (!Enabled()) {
    return false;
  }
  if (g_renderer) {
    return g_active.load(std::memory_order_acquire) != nullptr;
  }
  // The renderer asks the UI system for an overlay frame (overlay.h), so the first-launch dialogs (profile name,
  // ISO wizard, shader build) are drawn by it before the guest exists.
  g_overlay_channel = std::make_shared<OverlayChannel>();
  g_overlay_host = std::make_shared<OverlayHost>(ui, g_overlay_channel);

  Renderer::Options options;
  options.device = PlannedDeviceOptions(nullptr);  // shared with the pipeline prebuild
  options.device.game_session = true;
  // Match the D3D12 diagnostics that select full teardown in Renderer::Initialize.
#ifndef NDEBUG
  const bool teardown_diagnostics = true;
#else
  const bool teardown_diagnostics = options.device.debug_layer || larecomp::settings::mcla_gpu_validate.Get();
#endif
  options.device.stop_background_work = ReleasesDeviceAtExit(
      larecomp::settings::mcla_skip_gpu_teardown.Get(),
      larecomp::settings::mcla_fast_exit.Get(), teardown_diagnostics);
  options.device.force_refusal = larecomp::settings::mcla_gpu_force_refusal.Get();  // a test of the box below (not the prebuild's)
  options.swap_chain.vsync = larecomp::settings::mcla_gpu_vsync.Get();
  options.swap_chain.present_wait = larecomp::settings::mcla_gpu_present_wait.Get();
  options.swap_chain.test_d3d12_latency_one = larecomp::settings::debug_menu.Get() &&
      larecomp::settings::mcla_test_d3d12_latency_one.Get();
  g_renderer = new Renderer();
  if (!g_renderer->Initialize(window, options, g_overlay_channel, g_overlay_host)) {
    REXLOG_ERROR("[gpu] renderer startup failed; nothing will be presented");
    // The app closes next, with the log as the only word of why: say it here, in plain terms, with
    // what each backend said when it was refused (Device::refusals).
    const std::string& refusals = g_renderer->device().refusals();
    g_compatibility_chosen.store(ShowRefusalBox(ui, refusals), std::memory_order_release);
    g_overlay_host->Disconnect();
    return false;
  }
  const FallbackNotice fallback_notice =
      FallbackNoticeFor(g_graphics_backend_auto, g_renderer->device().fell_back());
  if (fallback_notice == FallbackNotice::kLogOnly) {
    // "auto" picked the API, not the player: a fallback is logged only, no box.
    if (!g_auto_adapter.empty()) {
      REXLOG_WARN("[gpu] Vulkan, which graphics_backend auto picked for '{}', could not be started "
                  "(the reason is above); D3D12 runs",
                  g_auto_adapter);
    } else {
      REXLOG_WARN("[gpu] {}, which graphics_backend auto picked, could not be started (the reason "
                  "is above); {} runs",
                  BackendName(g_renderer->device().requested_backend()), BackendName());
    }
  } else if (fallback_notice == FallbackNotice::kBox) {
    // The log has the reason; the player chose the API in the menu and would
    // otherwise never learn that another one runs.
    rex::ShowMessageBox(
        rex::MessageType::kWarning,
        std::string(BackendName(g_renderer->device().requested_backend())) +
            " could not be started on this machine, so the game runs on " + BackendName() +
            ". The reason is in the log. The API is chosen in the launcher (Graphics API) or with "
            "graphics_backend in larecomp.toml.");
  }
  g_guest_presenting.Reset();
  g_active.store(g_renderer, std::memory_order_release);

  // The fence hand-over, in this order: (a) take the retired
  // fence from the vblank thread, so nothing retires ahead of the render
  // thread; (b) turn the capture on, after which every fence the guest inserts
  // becomes a record; (c) one record that covers the fences inserted before
  // (b). In the normal order the guest has no device yet and (c) is a no-op.
  mcla::native_gfx::nocp::AcquireFenceRetirement();
  g_holds_retired_fence.store(true, std::memory_order_release);
  g_capture = new GuestCapture(g_renderer->stream(), larecomp::settings::mcla_gpu_verify_constants.Get());
  const auto initial_traffic = traffic_shadow::CaptureNextFrame(true);
  if (!g_capture->InitialTrafficFrame(initial_traffic)) {
    REXLOG_ERROR("[gpu] could not enqueue the initial traffic selector frame");
    delete g_capture;
    g_capture = nullptr;
    Shutdown(false);
    return false;
  }
  g_capture_active.store(g_capture, std::memory_order_release);
  REXLOG_INFO("[gpu] guest capture on (constant verification {})",
              larecomp::settings::mcla_gpu_verify_constants.Get() ? "on" : "off");
  if (const uint32_t device = mcla::native_gfx::GraphicsDeviceVa()) {
    auto* runtime = REX_RUNTIME();
    const uint8_t* base = runtime ? runtime->GetMembase().GetBase() : nullptr;
    if (base && g_capture->FenceCatchUp(base, device)) {
      REXLOG_WARN("[gpu] the guest's device {:#010x} existed before the capture; one fence "
                  "record covers the fences it inserted until now",
                  device);
    }
  }

  return true;
}

GuestCallToken BeforeGuestDraw(const uint8_t* base, uint32_t device) {
  if (GuestCapture* c = g_capture_active.load(std::memory_order_acquire)) {
    return c->BeforeDraw(base, device);
  }
  return GuestCallToken{};
}

void AfterGuestDrawIndexed(const GuestCallToken& token, const uint8_t* base, uint32_t device,
                           uint32_t primitive, int32_t base_vertex, uint32_t start_index,
                           uint32_t count) {
  if (!token.active) {
    return;
  }
  if (GuestCapture* c = g_capture_active.load(std::memory_order_acquire)) {
    c->AfterDraw(token, base, device, DrawKind::kIndexed, primitive, count, start_index,
                 base_vertex);
  }
}

void AfterGuestDrawVertices(const GuestCallToken& token, const uint8_t* base, uint32_t device,
                            uint32_t primitive, uint32_t start_vertex, uint32_t count) {
  if (!token.active) {
    return;
  }
  if (GuestCapture* c = g_capture_active.load(std::memory_order_acquire)) {
    c->AfterDraw(token, base, device, DrawKind::kAuto, primitive, count, start_vertex, 0);
  }
}

void AfterGuestBeginVertices(const GuestCallToken& token, const uint8_t* base, uint32_t device,
                             uint32_t primitive, uint32_t count, uint32_t stride,
                             uint32_t buffer) {
  if (!token.active) {
    return;
  }
  if (GuestCapture* c = g_capture_active.load(std::memory_order_acquire)) {
    c->AfterBeginVertices(token, base, device, primitive, count, stride, buffer);
  }
}

void AfterGuestEndVertices(const uint8_t* base, uint32_t device) {
  if (GuestCapture* c = g_capture_active.load(std::memory_order_acquire)) {
    c->AfterEndVertices(base, device);
  }
}

GuestCallToken BeforeGuestEvent(const uint8_t* base, uint32_t device, GuestEvent event,
                                uint32_t stack_pointer) {
  if (GuestCapture* c = g_capture_active.load(std::memory_order_acquire)) {
    return c->BeforeEvent(base, device, event, stack_pointer);
  }
  return GuestCallToken{};
}

// The After* of an event reaches the capture whenever its token is active, even
// once Shutdown began: it pops the pre-state Before* pushed on this thread, and
// a disabled capture writes nothing.
void AfterGuestClear(const GuestCallToken& token, const uint8_t* base, uint32_t device,
                     uint32_t caller, uint32_t flags, uint32_t rect, uint32_t color, float z,
                     uint32_t stencil) {
  if (token.active && g_capture) {
    g_capture->AfterClear(token, base, device, caller, flags, rect, color, z, stencil);
  }
}

void AfterGuestResolve(const GuestCallToken& token, const uint8_t* base, uint32_t device,
                       uint32_t caller, uint32_t flags, uint32_t source_rect,
                       uint32_t dest_texture, uint32_t dest_point, uint32_t dest_level,
                       uint32_t dest_slice, uint32_t clear_color, float clear_z) {
  if (token.active && g_capture) {
    g_capture->AfterResolve(token, base, device, caller, flags, source_rect, dest_texture,
                            dest_point, dest_level, dest_slice, clear_color, clear_z);
  }
}

void AfterGuestBeginTiling(const GuestCallToken& token, const uint8_t* base, uint32_t device,
                           uint32_t caller, uint32_t flags, uint32_t tile_count, uint32_t rects,
                           uint32_t clear_color, float clear_z, uint32_t clear_stencil) {
  if (token.active && g_capture) {
    g_capture->AfterBeginTiling(token, base, device, caller, flags, tile_count, rects,
                                clear_color, clear_z, clear_stencil);
  }
}

void AfterGuestEndTiling(const GuestCallToken& token, const uint8_t* base, uint32_t device,
                         uint32_t caller, uint32_t flags, uint32_t rects, uint32_t dest_texture,
                         uint32_t clear_color, float clear_z, uint32_t clear_stencil,
                         uint32_t params) {
  if (token.active && g_capture) {
    g_capture->AfterEndTiling(token, base, device, caller, flags, rects, dest_texture,
                              clear_color, clear_z, clear_stencil, params);
  }
}

void OnGuestFrameEnd(uint8_t* base) {
  if (!Enabled() || base == nullptr) {
    return;
  }
  // The game's own no-cache path: its command-buffer replay writes
  // PM4 that no hook sees. Held every frame because the guest turns the cache
  // back on. (The legacy occlusion.h comment predates the correction: it is a
  // command-buffer cache, not an occlusion query.)
  mcla::native_gfx::DisableGuestOcclusionQueries(base);
}

void OnGuestSwap(const uint8_t* base, uint32_t device, uint32_t front_buffer) {
  fallback::Watch().NoteFrame();  // one load while nothing is armed; a start that presented its frames did not crash (renderer_fallback.h)
  const auto target = g_next_present_target.exchange({}, std::memory_order_relaxed);
  const uint64_t tag = g_next_present_tag.exchange(0, std::memory_order_relaxed);  // capture mode
  const uint64_t update_seq = g_next_present_update.exchange(0, std::memory_order_relaxed);
  if (GuestCapture* c = g_capture_active.load(std::memory_order_acquire)) {
    traffic_shadow::PresentNextFrame([&](const auto& selection) {
      c->Present(base, device, front_buffer, target, tag, update_seq, selection);
    });
  }
}

void SetPresentObserver(PresentObserver observer) {
  g_present_observer.store(observer, std::memory_order_release);
}

void SetNextPresentTarget(PresentTarget target) {
  g_next_present_target.store(target, std::memory_order_relaxed);
}

void SetNextPresentUpdate(uint64_t seq) {
  g_next_present_update.store(seq, std::memory_order_relaxed);
}

void SetNextPresentTag(uint64_t tag) {
  g_next_present_tag.store(tag, std::memory_order_relaxed);
}

bool SchedulesPresents() {
#if defined(__APPLE__)
  return false;
#else
  // Frame generation (FSR's or DLSS's) presents through a pacer of its own, which the game's
  // latency reducer paces: no frame is held to a target then.
  return CanSchedulePresents(g_capture_active.load(std::memory_order_acquire) != nullptr,
                             FrameGenerationRunning(), DlssFrameGenerationRunning(),
                             latency::XellProxyInUse(), latency::XellBlocksSchedule(),
                             g_guest_presenting.Presenting());
#endif
}

int32_t LimitFrameRateForComposedPresents(int32_t limit) {
#if defined(_WIN32)
  const Renderer* renderer = g_active.load(std::memory_order_acquire);
  const uint32_t ceiling = renderer ? renderer->composed_present_ceiling() : 0;
  if (ceiling != 0) {
    // Account for presents made by the active generation pacer on the composed path.
    const uint32_t multiplier = DlssFrameGenerationRunning() ? DlssFrameGenerationMultiplier()
                                : FrameGenerationRunning() ? 2u : 1u;
    return render_wait::LimitRenderRateForPresents(limit, ceiling, multiplier);
  }
#endif
  return limit;
}

void OnGuestFenceInserted(uint32_t device, uint32_t value) {
  if (GuestCapture* c = g_capture_active.load(std::memory_order_acquire)) {
    c->Fence(device, value);
  }
}

void OnGuestLock(uint32_t resource, uint32_t level, uint32_t address, uint32_t size) {
  if (GuestCapture* c = g_capture_active.load(std::memory_order_acquire)) {
    g_guest_locks.fetch_add(1, std::memory_order_relaxed);
    if (c->Lock(resource, level, address, size)) {
      g_guest_locks_on_destinations.fetch_add(1, std::memory_order_relaxed);
    }
  }
}

void OnGuestSceneComposited(uint32_t bucket, uint32_t tag) {
  if (GuestCapture* c = g_capture_active.load(std::memory_order_acquire)) {
    c->Composite(bucket, tag);
  }
}

void hud_map_hold::SubmitSample(const view_hold::MapSample& sample) {
  if (GuestCapture* capture = g_capture_active.load(std::memory_order_acquire)) {
    capture->HudMapSample(sample);
  }
}

void env_hold::SubmitMarker(uint32_t bucket, uint32_t renderer, const Eye& eye) {
  if (GuestCapture* capture = g_capture_active.load(std::memory_order_acquire)) {
    capture->EnvMarker(bucket, renderer, eye);
  }
}

void OnGuestOcclusionEvent(const uint8_t* base, uint32_t query, bool is_begin) {
  if (GuestCapture* c = g_capture_active.load(std::memory_order_acquire)) {
    c->OcclusionEvent(base, query, is_begin);
  }
}

void OnGuestQueryGetData(const uint8_t* base, uint32_t query) {
  if (g_capture_active.load(std::memory_order_acquire) != nullptr) {
    occlusion::OnGuestGetData(const_cast<uint8_t*>(base), query);
  }
}

bool RetiresGuestFences() {
  return g_holds_retired_fence.load(std::memory_order_acquire) &&
         g_capture_active.load(std::memory_order_acquire) != nullptr;
}

void OnGuestGpuHangCheck(const uint8_t* base, uint32_t device) {
  // The guest calls this from its fence spin after ~5000 ticks without the
  // retired value moving -- in this mode, a render thread busy for that long
  // (creating many pipelines the first time it sees a scene) or one that
  // stopped. Reported, never fatal: the first call of a stall, then every 10 s.
  using Clock = std::chrono::steady_clock;
  static std::atomic<int64_t> last_report_ms{0};
  static std::atomic<uint64_t> calls{0};
  const uint64_t call = calls.fetch_add(1, std::memory_order_relaxed) + 1;
  const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             Clock::now().time_since_epoch())
                             .count();
  int64_t last = last_report_ms.load(std::memory_order_relaxed);
  if (last != 0 && now_ms - last < 10000) {
    return;
  }
  if (!last_report_ms.compare_exchange_strong(last, now_ms, std::memory_order_relaxed)) {
    return;
  }
  const mcla::native_gfx::GuestFenceState fence = mcla::native_gfx::ReadFenceState(base, device);
  Renderer::FenceProgress progress;
  if (Renderer* r = g_active.load(std::memory_order_acquire)) {
    progress = r->fence_progress();
  }
  REXLOG_WARN("[gpu] the guest reports its GPU as hung (call {}): device {:#010x} issued {} "
              "retired {} | render thread: {} records executed, {} fences published, last {} | "
              "retired fence held by the renderer: {} | the guest keeps waiting",
              call, device, fence.issued, fence.retired, progress.records_executed,
              progress.fences_published, progress.last_fence,
              g_holds_retired_fence.load(std::memory_order_relaxed) ? "yes" : "no");
}

void NoteGuestFenceWait(uint64_t wait_ns) {
  hitch::NoteGuestFence(wait_ns);
  g_fence_waits.fetch_add(1, std::memory_order_relaxed);
  g_fence_wait_ns.fetch_add(wait_ns, std::memory_order_relaxed);
}

void RequestResize(ResizeSource source) {
  if (Renderer* r = g_active.load(std::memory_order_acquire)) {
    r->RequestResize(source);
  }
}

// The hotkeys (LarecompApp::StartOverlays binds F11 / F10 / F2 as ui.bind.gpu_renderdoc_capture, gpu_trace_next and
// gpu_texture_dump). The SDK has no bind of its own on these keys any more, so nothing is unregistered first.
void RequestRenderDocCapture() {
  if (Renderer* r = g_active.load(std::memory_order_acquire)) {
    r->RequestCapture();
  }
}

// F10: raw trace of the next guest frame (frame_trace.h), for any scene the frame counter cannot be aimed at (menus,
// pause, photo mode).
void RequestFrameTrace() {
  if (Renderer* r = g_active.load(std::memory_order_acquire)) {
    r->RequestTrace();
    REXLOG_INFO("[gpu] trace: the frame after the next present will be written");
  }
}

// F2: every texture of the next frame to the dump folder, named after the game's texture and its dictionary, for
// texture mods (textures.h).
void RequestTextureDump() {
  if (Renderer* r = g_active.load(std::memory_order_acquire)) {
    r->RequestTextureDump();
  }
}

void RequestTextureDumpAll() {
  if (Renderer* r = g_active.load(std::memory_order_acquire)) {
    r->RequestTextureDumpAll();
  }
}

void RequestTextureReload() {
  if (Renderer* r = g_active.load(std::memory_order_acquire)) {
    r->RequestTextureReload();
  }
}

// The size the render scale is measured against: the picture's frame in the swap chain's size, for the
// ASPECT RATIO as it is now (so a change of the setting moves the scale at the next frame boundary, as a
// change of the window does). The window itself while the setting follows it; 0 before a size is published.
static mc::frame::Rect FrameOfPublishedWindow() {
  const uint64_t size = g_window_size.load(std::memory_order_relaxed);
  return mc::ultrawide::FrameFor(uint32_t(size >> 32), uint32_t(size));
}

PublishedWindowExtent GetPublishedWindowExtent() {
  const uint64_t size = g_window_size.load(std::memory_order_relaxed);
  return {uint32_t(size >> 32), uint32_t(size)};
}

#if defined(__APPLE__)
void SetCustomFullscreenResolution(uint32_t width, uint32_t height) {
  plume::setMetalCustomDrawableSize(width, height);
}

bool GetCustomFullscreenResolution(uint32_t& width, uint32_t& height) {
  return plume::getMetalCustomDrawableSize(width, height);
}
#endif

RenderScaleChoice PreviewRenderScale(double asked, bool fsr, FsrPreset preset) {
  const mc::frame::Rect frame = FrameOfPublishedWindow();
  return ChooseRenderScale(asked, fsr, preset, frame.w, frame.h);
}

RenderScaleChoice WantedRenderScale() {
  const mc::frame::Rect frame = FrameOfPublishedWindow();
  return ChooseWantedRenderScale(frame.w, frame.h);
}

void SetShaderPackFolder(const std::filesystem::path& folder) {
  g_shader_pack_folder = folder;
}

void SetShaderPackGate(std::function<bool()> gate) {
  g_shader_pack_gate = std::move(gate);
}

std::filesystem::path ShaderPackFolder() {
  return ShaderStore::BuildFolder(g_shader_pack_folder);
}

void SetCityPackHooks(CityPackHooks hooks) {
  g_city_pack_hooks = std::move(hooks);
}

std::filesystem::path CityPackFolder() {
  return ShaderPackFolder() /
      (larecomp::mods::Enabled(larecomp::mods::Route::kCityCache, larecomp::mods::WithoutMods())
           ? "city" : "city-unmodified");
}

bool ShaderPacksAttached() {
  Renderer* r = g_active.load(std::memory_order_acquire);
  return r && r->shader_packs_attached();
}

bool AttachShaderPacks(const std::filesystem::path& folder) {
  Renderer* r = g_active.load(std::memory_order_acquire);
  if (!r) {
    REXLOG_ERROR("[gpu] shader pack: cannot attach, the Plume renderer is not running");
    return false;
  }
  return r->AttachShaderPacks(folder.empty() ? g_shader_pack_folder : folder);
}

ShutdownProgress ReadShutdownProgress() {
  ShutdownProgress progress;
  const int state = g_shutdown_state.load(std::memory_order_acquire);
  if (state == kShutdownNotStarted) {
    return progress;
  }
  progress.started = true;
  progress.finished = state == kShutdownFinished;
  progress.stage = g_shutdown_stage.load(std::memory_order_relaxed);
  progress.driver_call = g_shutdown_driver_call.load(std::memory_order_relaxed);
  const int64_t moved = g_shutdown_moved.load(std::memory_order_relaxed);
  const int64_t ticks = SteadyTicks() - moved;
  using Tick = std::chrono::steady_clock::duration;
  progress.quiet_ms = ticks <= 0 ? 0 : std::chrono::duration_cast<std::chrono::milliseconds>(Tick(ticks)).count();
  return progress;
}

bool Shutdown(bool fast_exit) {
  // No new records; a guest thread inside a capture finishes against the
  // stream, which the render thread's Stop releases.
  if (GuestCapture* c = g_capture_active.exchange(nullptr, std::memory_order_acq_rel)) {
    c->Disable();
  }
  // UI thread: no UI pass touches the SDK's ImGui objects after this, even one
  // already posted (the SDK destroys them after OnShutdown).
  if (g_overlay_host) {
    g_overlay_host->Disconnect();
  }
  Renderer* r = g_active.exchange(nullptr, std::memory_order_acq_rel);
  const bool retained_renderer = r && r->Shutdown(fast_exit);
  // After the render thread stopped (or was let go): the fence records still
  // queued were dropped with it, and a guest thread waiting on one of them is
  // released by the vblank thread's next tick.
  if (g_holds_retired_fence.exchange(false, std::memory_order_acq_rel)) {
    mcla::native_gfx::nocp::ReleaseFenceRetirement();
  }
  return retained_renderer;
}

}  // namespace mcla::gpu
