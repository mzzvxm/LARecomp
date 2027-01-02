#pragma once
//
// LARecomp settings that were not REXCVAR_DEFINE lines of LARecomp: they lived in the fork's SDK or are new with the
// move to rexglue 0.11. Same scope and naming rule as the generated owners (settings/larecomp_settings.h):
// the member is the old flat name, the full name is `larecomp.<name>`.
//
#include <string>

#include <rex/setting.h>
#include <rex/types.h>

#include "gpu/volumetrics_strength.h"
#include "settings/step_cap.h"
#include "settings/immortal.h"
#include "settings/validated_setting.h"

namespace larecomp::settings {

class AppSettings final : public rex::SettingOwner {
 public:
  AppSettings() : SettingOwner("larecomp") {}

  // The fork SDK defined this (src/ui/rex_app.cpp). In 0.11 the renderer CHOICE is the SDK's `gpu.driver`:
  // "larecomp" (the default: LARecomp's no-command-processor driver, nocp_driver.h, which carries the Plume
  // renderer) or "any" / "d3d12" / "vulkan" (the SDK's Xenia GPU emulation, the old XENIA renderer). This setting
  // stays the graphics API of the Plume renderer; the XENIA renderer's API is the gpu.driver value itself.
  REX_SETTING(std::string, graphics_backend, "auto",
              "Graphics API of the Plume renderer: auto, d3d12, vulkan. Read at start-up. The XENIA renderer's API is "
              "the SDK's gpu.driver (d3d12 or vulkan), which also picks the renderer (larecomp, or the SDK's Xenia GPU)",
              rex::Allowed("auto", "d3d12", "vulkan"), rex::kRequiresRestart);

  // The three below were REXCVAR_DEFINE lines that cvar_convert.py cannot move (a validator, a default that is a
  // constant of another file); the script removes the old definitions (HAND_DEFINED) and rewrites their uses.
  //
  // THE TWO VALIDATORS THE CONVERSION DROPPED (the only two `.validator(` in the tree before the conversion,
  // `git grep "validator(" 4538f255 -- src`; the script's HAND_DEFINED set keeps their definitions out of the generated
  // headers):
  //   debug_menu       (mc_engine/debug_menu.cpp)         refused a write once InitDebugMenu had run.
  //                    NOW NATIVE: kInitOnly. The SDK freezes it just before OnInit (App::Init,
  //                    ISettingsRegistryControl::Freeze(kInitOnly)); a write after that fails with "can no longer
  //                    change", for the console, the settings panel and code. The old comment said the SDK never
  //                    enforced kInitOnly (nothing called FinalizeInit): 0.11 does.
  //   frame_step_cap   (mc_engine/hooks/frame_timing.cpp) "adaptive" or a number of ms (positive, finite).
  //                    RE-ADDED as settings/validated_setting.h's ValidatedString (the model has no validator trait;
  //                    a SettingBase whose Commit tests the text), with the same functions the reader uses
  //                    (settings/step_cap.h).
  REX_SETTING(bool, aa_custom_rt_lighting_fixes, true,
              "Custom RT, lighting, reflection, shadow & G-buffer fixes "
              "(Car RT 1-ray dither/sharpness/grazing-tear, self-hit retry, LOD0/hysteresis, traffic budget, "
              "CarRtDenoiseV2, AMD FSR Ray Regeneration, city RT hit pool, strict lamp grid, night G-buffer clear, "
              "RTAO quality & legacy denoiser, disable cheap AO). Live.",
              rex::kDebugOnly);

  REX_SETTING(bool, aa_custom_cpu_perf, true,
              "Custom CPU & frame performance optimizations "
              "(overlapping street-lamp draw batching, compact banded lamp/local shadow atlas pools, "
              "2-frame amortized clouds pano & conditional sun readback, AO moving-car stamp reuse). Live. "
              "Note: znver5/AVX-512 CPU compiler flags are build-time and always active in this exe.",
              rex::kDebugOnly);

  REX_SETTING(bool, debug_menu, false,
              "Unlock the hidden DEBUG menu and the developer settings, for testing and for bug reports. "
              "Turn it on with --debug_menu on the command line, REX_DEBUG_MENU=1 (or REX_LARECOMP_DEBUG_MENU=1) in the "
              "environment, or debug_menu = true in larecomp.toml. It cannot be changed while the game runs, and the "
              "game never writes it to the file. Settings changed in the DEBUG menu are not saved either.",
              rex::kInitOnly, rex::kDebugOnly);

  REX_SETTING(bool, dualsense_path_diag, false,
              "Development: log trigger writes, returned stick stability and game rumble requests once a second.",
              rex::kDebugOnly);
  REX_SETTING(bool, steering_trace, false,
              "Development: record steering input and vehicle response each update.", rex::kDebugOnly);
  REX_SETTING(bool, steering_precision, true,
              "Development: retain the online steering ramp's precision.", rex::kDebugOnly);

  // Force the native renderer to refuse the graphics device, exercising the compatibility renderer offer (gpu/renderer_fallback.h) even if
  // the device would otherwise work. mcla::gpu::Startup passes this flag through Device::Options.
  // Both APIs then fail at Device::Open. The dialog lists both errors and offers to write gpu.driver and restart.
  REX_SETTING(bool, mcla_gpu_force_refusal, false,
              "A test of the box that offers the compatibility renderer: both graphics APIs are refused on purpose, as if the graphics card "
              "could not run the native renderer, so the game shows that box (with its Use the compatibility renderer button) and stops instead "
              "of starting. Read at start. Debug only: use it as a launch argument; it is never saved.",
              rex::kInitOnly, rex::kDebugOnly);

  REX_SETTING(bool, mcla_renderer_notice_preview, false,
              "Development: show the compatibility renderer's pop-up over the running game, to look at it.",
              rex::kInitOnly, rex::kDebugOnly);

  REX_SETTING(rex::i32, mcla_lzx_damage_stream, 0,
              "A test of the pop-up for a damaged game file: spoil the compressed data of the stream with this number, counted from the "
              "start of the game, or from when this is set while it runs. Zero disables the test.",
              rex::kDebugOnly, rex::Range{0, 1000000});

  REX_SETTING(std::string, mcla_gpu_crash_diag, "auto",
              "GPU crash diagnostics: auto enables detailed capture for the launch after a GPU device loss. "
              "On always captures and off keeps only the basic loss report. Microsoft measured a 2-5% cost "
              "for D3D12 auto-breadcrumbs. Restart with --mcla_gpu_crash_diag=on or =off to override auto.",
              rex::Allowed("auto", "on", "off"), rex::kRequiresRestart, rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_force_device_removal, false,
              "D3D12 test: remove the game's graphics device once after submitting "
              "mcla_gpu_force_device_removal_frame or a later frame. "
              "The picture stops and the game needs a restart. Live. Vulkan requires an external driver reset.",
              rex::kDebugOnly);

  REX_SETTING(rex::i32, mcla_gpu_force_device_removal_frame, 120,
              "First submitted frame eligible for the forced device removal test, 120 by default. Live.",
              rex::kDebugOnly, rex::Range{1, 2147483647});

  REX_SETTING(rex::i32, mcla_gpu_force_swap_chain_loss, 0,
              "Release the swap chain once after this many guest presents to test recovery. "
              "The graphics device stays open. Zero disables the test. Live.",
              rex::kDebugOnly, rex::Range{0, 2147483647});

  REX_SETTING(bool, mcla_test_dlss_wrapper_refusal, false,
              "D3D12 test: decline DLSS frame generation's swap chain wrapper and restore ordinary "
              "presentation. Requires debug_menu. Read at startup.", rex::kInitOnly, rex::kDebugOnly);
  REX_SETTING(bool, mcla_test_xess_proxy_refusal, false,
              "D3D12 test: decline the XeSS frame generation proxy after releasing the old swap chain. "
              "Requires debug_menu. Read at startup.", rex::kInitOnly, rex::kDebugOnly);
  REX_SETTING(bool, mcla_test_xess_dump_inputs, false,
              "Dump the next XeSS HUD-less and UI inputs to the Director root. Turn off and on for a new dump. "
              "Requires debug_menu. Live.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_skip_gpu_teardown, true,
              "Leave the final GPU objects for the OS to reclaim at process exit. Requires mcla_fast_exit. "
              "GPU validation, the debug layer and debug builds use full teardown on a healthy device. "
              "After device loss, objects still used by workers stay alive until process exit. Read at quit. "
              "Turning this off also disables D3D12 driver background work from the next start.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_skip_car_body_decal, false,
              "Turn off both the game's body decal and the separate body shadows for measurement. Live.", rex::kDebugOnly);
  REX_SETTING(bool, mcla_gpu_use_game_car_body_decal, false,
              "Draw the game's body decal instead of the separate body shadows for comparison. Live.", rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_vol_strength, mcla::gpu::volumetrics::kDefaultStrengthWord,
              "Strength of the light beams and the haze lit by lamps, headlights and the sun. "
              "Levels 1 to 5. Live.", rex::Allowed("1", "2", "3", "4", "5"));

  REX_SETTING(std::string, render_wait_mode, "auto",
              "How the Plume render thread waits. auto (the default) and wait block until work or the present deadline. "
              "spin restores the previous polling behavior for A/B tests. Takes effect on the next wait.",
              rex::Allowed("auto", "wait", "spin"), rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_vk_present_pacing, false,
              "On Windows, limit windowed and borderless NVIDIA Vulkan presents to the display refresh or 120 FPS, "
              "whichever is lower (60 FPS if refresh is unknown). Lower frame limits still apply. Live within one second. "
              "Turn off for A/B tests of the Windows compositor.", rex::kDebugOnly);

  REX_SETTING(std::string, mcla_gpu_vk_sdr_hdr_transport, "auto",
              "Windowed NVIDIA Vulkan on Windows. Auto uses RGB10A2 with sRGB on SDR desktops and "
              "HDR10 at Windows SDR brightness on HDR desktops. Legacy uses the 8-bit SDR swap chain. Live.",
              rex::Allowed("auto", "legacy"), rex::kDebugOnly);

  REX_SETTING(bool, mcla_test_vk_sdr_transport_image_failure, false,
              "Simulate an SDR transport image allocation failure to test the BGRA8 fallback.",
              rex::kInitOnly, rex::kDebugOnly);

  REX_SETTING(rex::u32, cpu_limit_lp, 0,
              "At startup, restrict the game to the first N logical processors available in its affinity mask. "
              "0 leaves the affinity alone. For CPU scaling tests.",
              rex::kInitOnly, rex::kDebugOnly);

  REX_SETTING(bool, mcla_test_present_nowait, false,
              "Headless test only: drop D3D12 presents when DXGI would block. Requires debug_menu. "
              "Read at startup.",
              rex::kInitOnly, rex::kDebugOnly);

  REX_SETTING(bool, mcla_performance_card_log, false,
              "Log the F3 performance card's samples once a second while it is open. Live.",
              rex::kDebugOnly);

  REX_SETTING(bool, mcla_gpu_cross_adapter_present, true,
              "Avoid waiting for a busy display queue when another adapter drives the display. "
              "Applies with VSync, present wait, and frame generation off. Live, debug only.",
              rex::kDebugOnly);

  REX_SETTING(bool, mcla_test_d3d12_latency_one, false,
              "Test DXGI maximum frame latency of one on the D3D12 swap chain. "
              "Requires debug_menu. Read at startup. Applies with frame generation off.",
              rex::kInitOnly, rex::kDebugOnly);
  REX_SETTING(bool, mcla_test_skip_xess_defaults, false,
              "Skip automatic XeSS probing and XeLL passthrough for timing comparisons. "
              "Requires debug_menu. Read at startup.", rex::kInitOnly, rex::kDebugOnly);
  REX_SETTING(bool, mcla_test_xell_passthrough, false,
              "Send frame markers to XeLL without enabling its pacing. "
              "Requires debug_menu. Read at startup. D3D12 only.",
              rex::kInitOnly, rex::kDebugOnly);
  REX_SETTING(bool, mcla_test_xell_wrap, false,
              "Start XeLL frame IDs near their wrap when a XeSS proxy is installed. "
              "Requires debug_menu and XeLL pass-through. Read at startup.",
              rex::kInitOnly, rex::kDebugOnly);
  REX_SETTING(bool, mcla_test_xess_sr, false,
              "Enable XeSS upscaling when selected. "
              "Requires debug_menu. Read at startup. Windows only.",
              rex::kInitOnly, rex::kDebugOnly);
  REX_SETTING(bool, mcla_test_xess_present_capture, false,
              "Capture XeSS frame generation presents for inspection. "
              "Requires debug_menu. Read at startup. D3D12 only.",
              rex::kInitOnly, rex::kDebugOnly);

  ValidatedString frame_step_cap{
      this, "frame_step_cap", "adaptive",
      "How far one frame may advance the game's clock after a stall (a texture-streaming hitch, a "
      "long load): the step is cut to this and the game plays that instant in slow motion, as the "
      "console did, instead of jumping ahead. adaptive (the default) is 1.5 times "
      "the recent median frame time, never below 34 ms or above 125 ms: about 34 ms at 60 FPS, 50 ms "
      "at a steady 30 FPS (so a slow PC never runs in slow motion). Or a number of milliseconds for a "
      "fixed cap, 16 to 1000 (125 was the old fixed cap). The cap cannot be turned off, and the "
      "MCLA_MAX_FRAME_MS environment variable, when set, wins (as a fixed number).",
      &IsValidStepCap, "is neither adaptive nor a number of milliseconds", rex::kDebugOnly};

  // rmr::kDefaultPort (mc_engine/online/rate_my_ride/rmr_protocol.h); rmr_client.cpp static_asserts the two agree.
  REX_SETTING(rex::i32, rmr_server_port, 31002,
              "TCP port of the Rate My Ride server when it runs on the relay host "
              "(default 31002). A port typed into rmr_server overrides it.");
};

inline larecomp::StaticImmortal<AppSettings> g_app_storage;
inline constexpr AppSettings& g_app = g_app_storage.value;
constinit inline auto& graphics_backend = g_app.graphics_backend;
constinit inline auto& aa_custom_rt_lighting_fixes = g_app.aa_custom_rt_lighting_fixes;
constinit inline auto& aa_custom_cpu_perf = g_app.aa_custom_cpu_perf;
constinit inline auto& debug_menu = g_app.debug_menu;
constinit inline auto& dualsense_path_diag = g_app.dualsense_path_diag;
constinit inline auto& steering_trace = g_app.steering_trace;
constinit inline auto& steering_precision = g_app.steering_precision;
constinit inline auto& mcla_gpu_force_refusal = g_app.mcla_gpu_force_refusal;
constinit inline auto& mcla_gpu_crash_diag = g_app.mcla_gpu_crash_diag;
constinit inline auto& mcla_lzx_damage_stream = g_app.mcla_lzx_damage_stream;
constinit inline auto& mcla_renderer_notice_preview = g_app.mcla_renderer_notice_preview;
constinit inline auto& mcla_gpu_force_device_removal = g_app.mcla_gpu_force_device_removal;
constinit inline auto& mcla_gpu_force_device_removal_frame = g_app.mcla_gpu_force_device_removal_frame;
constinit inline auto& mcla_gpu_force_swap_chain_loss = g_app.mcla_gpu_force_swap_chain_loss;
constinit inline auto& mcla_test_dlss_wrapper_refusal = g_app.mcla_test_dlss_wrapper_refusal;
constinit inline auto& mcla_test_xess_proxy_refusal = g_app.mcla_test_xess_proxy_refusal;
constinit inline auto& mcla_test_xess_dump_inputs = g_app.mcla_test_xess_dump_inputs;
constinit inline auto& mcla_skip_gpu_teardown = g_app.mcla_skip_gpu_teardown;
constinit inline auto& mcla_gpu_skip_car_body_decal = g_app.mcla_gpu_skip_car_body_decal;
constinit inline auto& mcla_gpu_use_game_car_body_decal = g_app.mcla_gpu_use_game_car_body_decal;
constinit inline auto& mcla_gpu_vol_strength = g_app.mcla_gpu_vol_strength;
constinit inline auto& render_wait_mode = g_app.render_wait_mode;
constinit inline auto& mcla_gpu_vk_present_pacing = g_app.mcla_gpu_vk_present_pacing;
constinit inline auto& mcla_gpu_vk_sdr_hdr_transport = g_app.mcla_gpu_vk_sdr_hdr_transport;
constinit inline auto& mcla_test_vk_sdr_transport_image_failure = g_app.mcla_test_vk_sdr_transport_image_failure;
constinit inline auto& cpu_limit_lp = g_app.cpu_limit_lp;
constinit inline auto& mcla_test_present_nowait = g_app.mcla_test_present_nowait;
constinit inline auto& mcla_performance_card_log = g_app.mcla_performance_card_log;
constinit inline auto& mcla_gpu_cross_adapter_present = g_app.mcla_gpu_cross_adapter_present;
constinit inline auto& mcla_test_d3d12_latency_one = g_app.mcla_test_d3d12_latency_one;
constinit inline auto& mcla_test_skip_xess_defaults = g_app.mcla_test_skip_xess_defaults;
constinit inline auto& mcla_test_xell_passthrough = g_app.mcla_test_xell_passthrough;
constinit inline auto& mcla_test_xell_wrap = g_app.mcla_test_xell_wrap;
constinit inline auto& mcla_test_xess_sr = g_app.mcla_test_xess_sr;
constinit inline auto& mcla_test_xess_present_capture = g_app.mcla_test_xess_present_capture;
constinit inline auto& frame_step_cap = g_app.frame_step_cap;
constinit inline auto& rmr_server_port = g_app.rmr_server_port;

}  // namespace larecomp::settings
