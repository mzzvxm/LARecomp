// The pages of the hidden DEBUG menu. See debug_menu_pages.h.

#include "debug_menu_pages.h"
#include "settings/immortal.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "settings/larecomp_settings.h"
#include <rex/logging/log_category.h>
#include <rex/kernel/title_runtime.h>
#include <rex/ui/ui_system.h>

#include "mc_engine/sdk_access.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "debug_menu.h"

namespace mcla_menu {

namespace {

// ── Value tables ───────────────────────────────────────────────────────
//
// Names stay inside A-Z, 0-9, space, '+', '.' and parentheses like every row of the pause menu, and
// no ':' or '/' (the value's text is also the name of a Flash element, pause_menu.cpp "speed-unit note").

template <typename T, std::size_t N>
constexpr int Len(const T (&)[N]) {
    return int(N);
}

// An INT32 cvar of 0 and 1 (frame_pacing): a Bool row would write "true" and "false".
constexpr const char* kOffOnVals[]  = {"0", "1"};
constexpr const char* kOffOnNames[] = {"OFF", "ON"};
constexpr const char* kOffOnTextVals[] = {"off", "on"};
// How often an AI racer's driving line is improved (race_line_max_hz): the cvar is the number of jobs a second, 0 = every frame.
constexpr const char* kRaceLineVals[]  = {"0", "30", "60"};
constexpr const char* kRaceLineNames[] = {"EVERY FRAME", "30 A SECOND", "60 A SECOND"};

constexpr const char* kCabinSunVals[] = {"0", "1", "2", "3", "4", "5"};
constexpr const char* kCabinSunNames[] = {"OFF", "CONTACT", "CAR MAP", "CAR RT", "FILL", "OWN CAR OFF"};

constexpr const char* kRenderWaitVals[] = {"auto", "wait", "spin"};
#if defined(LARECOMP_HAS_GPU) && defined(_WIN32)
constexpr const char* kSdrTransportVals[] = {"auto", "legacy"};
constexpr const char* kSdrTransportNames[] = {"AUTO", "LEGACY"};
#endif
constexpr const char* kRenderWaitNames[] = {"AUTO", "WAIT", "SPIN"};

constexpr const char* kCrashDiagVals[] = {"auto", "on", "off"};
constexpr const char* kCrashDiagNames[] = {"AUTO", "ON", "OFF"};

constexpr const char* kFreecamVals[]  = {"off", "free"};
constexpr const char* kFreecamNames[] = {"OFF", "ON"};
constexpr double kCamSpeedVals[]      = {10.0, 20.0, 40.0, 80.0, 150.0, 300.0};
constexpr double kCamSensVals[]       = {0.5, 1.0, 1.5, 2.5, 4.0, 6.0, 10.0};

// The 64 shots menu_cam_slot can pin (0-63).
struct SlotTable {
    double v[64];
};
constexpr SlotTable MakeSlotTable() {
    SlotTable t{};
    for (int i = 0; i < 64; ++i) t.v[i] = double(i);
    return t;
}
constexpr SlotTable kMenuCamSlots = MakeSlotTable();

// Which render phase bits SHADOWS clears (SHADOW PHASES).
//
// STOCK is what the game's own `noshadows` switch clears: the sun cascade phases
// 0x20/0x40/0x80/0x100 plus 0x2000/0x4000. Measured at midnight those are not even in
// renderer+364, so clearing them does nothing: the shadow that is actually drawn comes from phase
// 0x400, which sub_823112C0 routes to the shadowNight / shadowFastBlend technique group and which
// `noshadows` leaves alone. Hence BLEND.
//
// ALL also takes 0x10/0x200/0x800, which are live passes unrelated to shadows; it corrupts the
// frame and is only useful for narrowing a phase down. (These lists were rows of the normal
// PERFORMANCE pages.)
constexpr const char* kShadowBitVals[]  = {"0x61E0", "0x400", "0x65E0", "0x7DF0"};
constexpr double kGiDaylightRecovery[] = {-1.0, 0.0, 0.03125, 0.0625, 0.125};
constexpr const char* kShadowBitNames[] = {"STOCK", "BLEND ONLY", "STOCK+BLEND", "ALL (BREAKS)"};
constexpr double kBreakFpsVals[]        = {0.0, 5.0, 10.0, 15.0, 20.0, 30.0, 60.0};
// Capture mode (the trailer toolkit): frames a second of the fixed step and of a take; 0 is off.
constexpr double kFixedStepVals[]       = {0.0, 24.0, 30.0, 60.0, 120.0, 240.0};
constexpr double kCaptureFpsVals[]      = {0.0, 24.0, 30.0, 60.0, 120.0};

// Rear-view mirror cost controls (hooks/rear_view_cheap.h). All default off. Distances are in metres, and zero disables a distance control.
constexpr double kRearFarVals[]            = {0.0, 100.0, 150.0, 250.0, 400.0};
constexpr double kRearFovVals[]            = {1.0, 0.8, 0.6, 0.5, 0.4, 0.3};
constexpr double kRearCityVals[]           = {0.0, 40.0, 60.0, 100.0, 150.0, 250.0};
constexpr const char* kRearCarsMaxVals[]   = {"0", "1", "2", "3", "4", "6"};
constexpr const char* kRearCarsMaxNames[]  = {"ALL", "1", "2", "3", "4", "6"};
constexpr const char* kRearCarsLevelVals[]  = {"0", "1", "2"};
constexpr const char* kRearCarsLevelNames[] = {"AS CHOSEN", "MID+", "COARSEST"};
constexpr const char* kRearEveryVals[]     = {"1", "2", "3", "4"};
constexpr const char* kRearEveryNames[]    = {"EVERY FRAME", "1 IN 2", "1 IN 3", "1 IN 4"};

#if defined(LARECOMP_HAS_GPU)
constexpr const char* kAoViewVals[]  = {"0", "1", "2", "3", "4", "5", "6"};
constexpr const char* kAoViewNames[] = {"OFF", "FACTOR", "VISIBILITY", "AMBIENT SHARE",
                                        "NORMALS", "DISTANCE", "HISTORY"};
constexpr double kAoHistoryVals[]    = {1.0, 2.0, 4.0, 8.0, 12.0, 16.0, 32.0, 64.0};
constexpr double kAoFadeEndVals[]    = {20.0, 40.0, 80.0, 160.0, 320.0, 640.0, 1000.0};
constexpr const char* kHdrViewVals[]  = {"0", "1", "2", "3", "4", "5"};
constexpr const char* kHdrViewNames[] = {"OFF", "UI ONLY", "SCENE ONLY", "UI COVERAGE",
                                         "OVER WHITE", "DIFFERENCE"};
// What the deferred local light pass lights (mcla_gpu_local_lights_sources, a sum of bits: gpu/local_lights_rules.h): none, the frame's surface lights, the police light bars, the
// head lamps of the cars the headlight stage does not light, the cars' rear lamps, the lamps of mods outside their grid, and the police bars + the cars' lamps + the mods' (4 + 8 + 16 + 32).
// The test lamp (2) and the lamp A/B (mcla_gpu_local_lights_ab, read at start) stay cvars of the lamp tests.
constexpr const char* kLocalLightSourceVals[]  = {"0", "1", "4", "8", "16", "32", "60"};
constexpr const char* kLocalLightSourceNames[] = {"NONE", "FRAME LIGHTS", "POLICE BARS", "HEAD LAMPS", "REAR LAMPS", "MOD LAMPS", "CARS + MODS"};
// Which of the two lights the cars' headlights (mcla_gpu_headlight_pass, gpu/headlight_pass_rules.h): the lit shaders' own variant (FORWARD), the deferred local light pass with the
// atlas shadows (PASS), or both added together (BOTH: the difference pictures).
constexpr const char* kHeadlightRouteVals[]  = {"forward", "pass", "both"};
constexpr const char* kHeadlightRouteNames[] = {"FORWARD", "PASS", "BOTH"};
// The neon light's multiplier (mcla_gpu_neon_light_gain, gpu/local_lights_sources.h): 1 is the tuned underglow, 0 puts the neon's light out, 0.5 / 2 / 4 are the softer and stronger
// arms of the tuning pictures. Its reach's scale (mcla_gpu_neon_light_reach): 1 is the tier's reach (5 / 5.5 / 6 m), 0.8 and 1.3 are the pictures' softer and stronger arms.
constexpr double kNeonGainVals[]          = {0.0, 0.5, 1.0, 2.0, 4.0};
constexpr double kNeonReachVals[]         = {0.5, 0.8, 1.0, 1.3, 1.6, 2.0};
constexpr const char* kMarkerLevelVals[]  = {"0", "1", "2"};
constexpr const char* kMarkerLevelNames[] = {"FRAME", "PHASES", "DETAIL"};
constexpr double kGhostLogVals[]          = {0.0, 1.0, 10.0, 60.0, 300.0};
constexpr double kMipBiasVals[]           = {-2.0, -1.5, -1.0, -0.5, 0.0, 0.5};
constexpr double kMemoryLogVals[]         = {0.0, 60.0, 300.0, 1800.0};
constexpr double kVramLogVals[]           = {0.0, 60.0, 300.0, 600.0, 1800.0};
constexpr const char* kGlowVisibilityVals[]  = {"game", "soft"};
constexpr const char* kGlowVisibilityNames[] = {"GAME", "SOFT"};
// The UI sharpening's strength (ui_sharp.h, mcla_ui_sharp_strength): 1 is the default, 0.5 half of it, 2 a harder edge; 0 does nothing (the Dbl row shows it as NONE).
constexpr double kUiSharpVals[]           = {0.0, 0.5, 1.0, 1.5, 2.0};
// The share of the game's own UI the picture shows (the trailer toolkit's HUD fade); 1 is the game's frame.
constexpr double kHudAlphaVals[]          = {1.0, 0.75, 0.5, 0.25, 0.0};
#endif

// ── The tables ─────────────────────────────────────────────────────────
//
// Every cvar named here is tagged .debug_only(). tools/check_settings_exposure.py reads these
// tables (they start with kDebug) and fails on a cvar that is not, or that is restart-only: a setting
// that is only read at start belongs to a launch argument, not a row here (a debug row is never saved,
// so it could not be kept for the next start).

// Each submenu row opens its own debug page.
const ItemDef kDebugHubItems[] = {
    Bool("PM_RxDbgCustomRtFixes", "aa_custom_rt_lighting_fixes", "RT/LIGHTING FIXES: "),
    Bool("PM_RxDbgCustomPerf", "aa_custom_cpu_perf", "CPU/PERF OPTS: "),
    Submenu("PM_RxDbgSubFixes", "FIXES",       "RxDbgFixesMenu"),
#if defined(LARECOMP_HAS_GPU)
    NativeOnly(Submenu("PM_RxDbgSubFixes2", "PICTURE FIXES", "RxDbgFixes2Menu")),
    NativeOnly(Submenu("PM_RxDbgSubGpuFixes", "RENDERER FIXES", "RxDbgGpuFixesMenu")),
    NativeOnly(Submenu("PM_RxDbgSubLightingFixes", "LIGHTING FIXES", "RxDbgLightingFixesMenu")),
#endif
    Submenu("PM_RxDbgSubPerf",  "PERFORMANCE", "RxDbgPerfMenu"),
    Submenu("PM_RxDbgSubRend",  "RENDERING",   "RxDbgRendMenu"),
    Submenu("PM_RxDbgSubCam",   "CAMERA",      "RxDbgCamMenu"),
    Submenu("PM_RxDbgSubTools", "TOOLS",       "RxDbgToolsMenu"),
    Submenu("PM_RxDbgSubLog",   "LOGGING",     "RxDbgLogMenu"),
    Submenu("PM_RxDbgSubInfo",  "INFO",        "RxDbgInfoMenu"),
};

// FIXES: each fix of the recomp's game code (timing, camera, menus, input) with the switch that turns it off, to see
// whether it caused a bug (kept as triage switches). The rows are the cvars as they are: the
// page makes no new switch. A page holds at most 24 rows (pause_menu.cpp kMaxRowsPerMenu: a page over it is refused whole
// and does not open; tools/check_menu_rows.py fails on it), so the fixes of the Plume renderer's picture are the next
// page's (PICTURE FIXES, kDebugPictureFixesItems) and a new fix switch goes to the one it belongs to. The reset row ends this page.
const ItemDef kDebugFixesItems[] = {
#if defined(LARECOMP_HAS_GPU) && defined(_WIN32)
    // CHECK: flip both values in the live FIXES page on the HDR-desktop proof build.
    NativeOnly(Str("PM_RxDbgSdrTransport", "mcla_gpu_vk_sdr_hdr_transport", "VULKAN SDR TRANSPORT: ",
                   kSdrTransportVals, kSdrTransportNames, Len(kSdrTransportVals))),
#endif
    Bool("PM_RxDbgRealDelta",  "real_frame_delta",          "REAL FRAME DELTA: "),
    // The AI racers' driving line is improved at most this often per racer (hooks/race_line.cpp): 30 is the console's rate; EVERY FRAME is the old behaviour.
    Str("PM_RxDbgRaceLine",    "race_line_max_hz",          "RACE LINE RATE: ",
        kRaceLineVals, kRaceLineNames, Len(kRaceLineVals)),
    Bool("PM_RxDbgChassis",    "smooth_chassis_depth",      "SUSPENSION FIX: "),
    Bool("PM_RxDbgChaseCam",   "smooth_chase_cam",          "SMOOTH CHASE CAM: "),
    Bool("PM_RxDbgVehPhysics", "smooth_vehicle_physics",    "SMOOTH VEHICLE PHYSICS: "),
    Bool("PM_RxDbgCamTrans",   "smooth_camera_transitions", "SMOOTH CAMERA TRANSITIONS: "),
    Bool("PM_RxDbgShakeFix",   "scale_camera_shake",        "CAMERA SHAKE FIX: "),
    Bool("PM_RxDbgCountdown",  "ui_countdown_fix",          "COUNTDOWN FIX: "),
    Bool("PM_RxDbgKeyRepeat",  "ui_input_repeat_30hz",      "MENU KEY REPEAT: "),
    Bool("PM_RxDbgMenuInput",  "ui_advance_on_input",       "MENU INPUT: "),
    Bool("PM_RxDbgMenu3d",     "ui_interpolate_camera",     "SMOOTH MENU 3D: "),
    // Smooth UI: every menu, pop-up, map panel and the HUD steps at the console's 30 a second and is drawn between
    // its last two steps (hooks/ui_smooth.cpp). It was a row of DISPLAY; it is a switch to look for a UI bug with now.
    Bool("PM_RxDbgSmoothUi",   "ui_interpolate",            "SMOOTH UI: "),
    // The neon underglow's pulse held on the console's 30 Hz clock (hooks/neon_pulse.cpp).
    Bool("PM_RxDbgNeonPulse",  "mcla_fix_neon_30hz",        "NEON PULSE 30 HZ: "),
    // The smoke of a closed race checkpoint fades at the console's rate at every frame rate (hooks/checkpoint_effect_fade.cpp).
    Bool("PM_RxDbgCpFade",     "mcla_fix_checkpoint_fade",  "CHECKPOINT SMOKE: "),
    // The process ends right after the orderly shutdown, without the destructors of the exit (exit_fast.h); read when the game closes.
    Bool("PM_RxDbgFastExit",   "mcla_fast_exit",           "FAST EXIT: "),
    Bool("PM_RxDbgSkipGpuTear", "mcla_skip_gpu_teardown",   "SKIP GPU TEARDOWN: "),
    // The native keyboard (keyboard_native.cpp) is always on; this turns it off to tell whether a bug is its (off = the keyboard does nothing).
    Bool("PM_RxDbgNativeKb",   "keyboard_native",           "NATIVE KEYBOARD: "),
    // Button prompts follow the device in use on every screen (hooks/ui.cpp, keyboard_native.cpp): the glyph bitmaps are painted, the movies' platform flag stays on Xbox. Off = the
    // older way (the flag shows the PlayStation set; screens already open keep their glyphs until reopened; only the key caps are painted).
    Bool("PM_RxDbgPromptsLive", "prompts_live",             "LIVE BUTTON PROMPTS: "),
    // Quick keyboard steering (keyboard_native.cpp KeySteerScope): the keys ramp to full lock and back. Off = like a stick pushed all the way, at the game's own speed.
    Bool("PM_RxDbgSteerRamp",  "kb_steer_ramp",             "KEYBOARD STEER RAMP: "),
    Bool("PM_RxDbgGuestDensity", "mcla_fix_guest_density_work", "DENSITY LOOKUP: "),
    Bool("PM_RxDbgGuestMirror", "mcla_fix_guest_mirror_work", "MIRROR CAR LOOKUP: "),
    NativeOnly(Bool("PM_RxDbgUiSharpBackground", "mcla_gpu_ui_sharp_background", "UI PIPELINE FALLBACK: ")),
    Action("PM_RxDbgFixReset", kActionDebugReset),
};

#if defined(LARECOMP_HAS_GPU)
constexpr const char* kRtAoDenoiseVals[] = {"auto", "ours", "off"};
constexpr const char* kRtAoDenoiseNames[] = {"TEMPORAL", "LEGACY", "OFF"};

// CHECK: open Renderer Fixes and toggle a reflection switch in the live menu.
const ItemDef kDebugRendererFixesItems[] = {
    NativeOnly(Bool("PM_RxDbgCityRtFixed", "mcla_gpu_city_rt_fixed_selection", "CITY RT FIXED SELECTION: ")),
    NativeOnly(Bool("PM_RxSharpUi", "mcla_ui_sharp", "SHARP UI: ")),
    NativeOnly(Bool("PM_RxSharpMinimap", "mcla_ui_minimap_scale", "SHARP MINIMAP: ")),
    NativeOnly(Bool("PM_RxDbgSpecularOcclusion", "mcla_gpu_specular_occlusion", "REFLECTION FALLBACK OCCLUSION: ")),
    NativeOnly(Bool("PM_RxDbgUpInputsLean", "mcla_gpu_upscaler_inputs_lean", "COMBINED UPSCALER INPUT PASSES: ")),
    NativeOnly(Bool("PM_RxDbgLampFringe", "mcla_gpu_glow_neutral", "REFLECTED LAMP FRINGE FIX: ")),
    NativeOnly(Bool("PM_RxDbgWaterBlock", "mcla_gpu_reflection_marker", "WATER DARK BLOCK FIX: ")),
    NativeOnly(Bool("PM_RxDbgImpostorSize", "mcla_gpu_impostor_native_size", "NATIVE FOLIAGE BAKE: ")),
    NativeOnly(Bool("PM_RxDbgHudMapHold", "mcla_gpu_hud_map_hold", "HUD RADAR HOLD: ")),
    NativeOnly(Bool("PM_RxDbgSsrClassify", "mcla_gpu_ssr_classify", "REFLECTION TILE CLASSIFICATION: ")),
    NativeOnly(Bool("PM_RxDbgSsrHandoff", "mcla_gpu_ssr_handoff", "REFLECTION FALLBACK HANDOFF: ")),
    NativeOnly(Bool("PM_RxDbgRtDenoiseV2", "mcla_gpu_rt_denoise_v2", "RT DENOISE V2: ")),
    NativeOnly(Bool("PM_RxDbgGarageFx", "mcla_gpu_garage_fx", "GARAGE FX: ")),
    NativeOnly(Bool("PM_RxDbgCarHistoryTiles", "mcla_gpu_car_history_tiles", "CAR HISTORY TILES: ")),
    NativeOnly(Bool("PM_RxDbgCarRtPaintOneRay", "mcla_gpu_car_rt_paint_one_ray", "RT PAINT ONE RAY: ")),
    NativeOnly(Bool("PM_RxDbgEnvHold", "mcla_gpu_env_hold", "ENVIRONMENT MAP HOLD: ")),
    NativeOnly(Bool("PM_RxDbgEnvFallback", "mcla_gpu_env_fallback", "REFLECTION ENVIRONMENT FALLBACK: ")),
    NativeOnly(Bool("PM_RxDbgSsrSurfaceHistory", "mcla_gpu_ssr_surface_history", "REFLECTION MOTION FIX: ")),
    NativeOnly(Bool("PM_RxDbgVramSavings", "mcla_gpu_vram_savings", "VRAM SAVINGS: ")),
    NativeOnly(Bool("PM_RxDbgRtDesc", "mcla_gpu_rt_descriptor_memo", "RT DESCRIPTOR CACHE: ")),
    NativeOnly(Bool("PM_RxDbgResolveLayout", "mcla_gpu_resolve_layout_memo", "RESOLVE LAYOUT CACHE: ")),
    NativeOnly(Bool("PM_RxDbgConstBatch", "mcla_gpu_batch_constant_banks", "BATCH CONSTANT BANKS: ")),
    NativeOnly(Bool("PM_RxDbgFetchRaw", "mcla_gpu_fetch_memo_raw", "FETCH MEMO RAW: ")),
    NativeOnly(Bool("PM_RxDbgOnlineViewOld", "mcla_gpu_online_view_legacy", "ONLINE VIEW OLD RULE: ")),
};

// CHECK: open this page and flip a sun and an atmosphere switch in the live menu.
const ItemDef kDebugLightingFixesItems[] = {
    NativeOnly(Bool("PM_RxDbgCityRtSelect", "mcla_gpu_city_rt_shadow_selective", "SELECTIVE SUN RAYS: ")),
    NativeOnly(Bool("PM_RxDbgCarShadowReuse", "mcla_gpu_car_shadow_reuse", "CAR SHADOW REUSE: ")),
    NativeOnly(Bool("PM_RxDbgLightShadowBands", "mcla_gpu_light_shadow_bands", "LIGHT SHADOW DISTANCE BANDS: ")),
    NativeOnly(Bool("PM_RxDbgLightComposite", "mcla_gpu_light_composite", "LIGHT COMPOSITE: ")),
    NativeOnly(Bool("PM_RxDbgNeonCabinRuleOff", "mcla_gpu_neon_cabin_rule_off", "NEON CABIN BYPASS: ")),
    NativeOnly(Bool("PM_RxDbgGuestShadow", "mcla_fix_guest_shadow_work", "TRAFFIC SHADOW WORK: ")),
    NativeOnly(Bool("PM_RxDbgShadowSchedule", "mcla_gpu_shadow_schedule", "SUN CASCADE SCHEDULE: ")),
    NativeOnly(Bool("PM_RxDbgGiFieldSchedule", "mcla_gpu_rt_gi_field_schedule", "RT BOUNCE FIELD SCHEDULE: ")),
    NativeOnly(Bool("PM_RxDbgShadowVisibleFar", "mcla_gpu_shadow_visible_far", "SUN CASCADE VISIBLE FAR: ")),
    NativeOnly(Bool("PM_RxDbgShadowStableFit", "mcla_gpu_shadow_stable_fit", "SUN CASCADE STABLE FIT: ")),
    NativeOnly(Bool("PM_RxDbgShadowProbe", "mcla_gpu_shadow_filter_early_out", "SUN SHADOW EARLY OUT: ")),
    NativeOnly(Bool("PM_RxDbgTrafficReach", "mcla_gpu_traffic_shadows_reach", "TRAFFIC SHADOW REACH: ")),
    NativeOnly(Bool("PM_RxDbgSkipCarBodyDecal", "mcla_gpu_skip_car_body_decal", "SKIP CAR BODY DECAL: ")),
    NativeOnly(Bool("PM_RxDbgGameCarBodyDecal", "mcla_gpu_use_game_car_body_decal", "GAME CAR BODY DECAL: ")),
    NativeOnly(Bool("PM_RxDbgAtmMerge", "mcla_gpu_atmosphere_merge", "MERGE ATMOSPHERE BLENDS: ")),
    NativeOnly(Bool("PM_RxDbgAtmViews", "mcla_gpu_atmosphere_menu_views", "MENU ATMOSPHERE: ")),
    NativeOnly(Bool("PM_RxDbgVolAmortize", "mcla_gpu_vol_amortize", "REUSE VOLUME SAMPLES: ")),
    NativeOnly(Bool("PM_RxDbgSsgiQuarter", "mcla_gpu_ssgi_quarter", "QUARTER-SIZE BOUNCE: ")),
    NativeOnly(Bool("PM_RxDbgAoCheap", "mcla_gpu_ao_cheap", "COMBINED AO FILTER: ")),
    NativeOnly(Bool("PM_RxDbgAoBitmask", "mcla_gpu_ao_bitmask", "FINITE THICKNESS AO: ")),
    NativeOnly(Str("PM_RxDbgRtAoDenoise", "mcla_gpu_rtao_denoise", "RT AO FILTER: ",
                   kRtAoDenoiseVals, kRtAoDenoiseNames, Len(kRtAoDenoiseVals))),
    NativeOnly(Bool("PM_RxDbgCityCarCover", "mcla_gpu_city_rt_car_coverage", "CITY RT CAR COVERAGE: ")),
};

// PICTURE FIXES: the fixes of the Plume renderer's picture (dither, bloom and exposure at a render scale, the car chrome, the noise of the
// stochastic effects), each with the switch that turns it off. The rows were the second half of FIXES, which had 30 rows against the 24 a page can
// hold. Every row is NativeOnly, so the hub lists the page only while the Plume renderer runs.
const ItemDef kDebugPictureFixesItems[] = {
    NativeOnly(Str("PM_RxDbgCabinSun", "mcla_gpu_cabin_sun_shadow", "CABIN SUN FIX: ",
                   kCabinSunVals, kCabinSunNames, Len(kCabinSunVals))),
    NativeOnly(Bool("PM_RxDbgDither", "mcla_gpu_present_dither", "PRESENT DITHER: ")),
    NativeOnly(Bool("PM_RxDbgA2c",    "mcla_gpu_a2c_dither_all", "ALPHA TO MASK FIX: ")),
    // The glow of lights keeps its size above a render scale of 1x: the bloom's Gaussian taps follow the
    // scale. The renderer reads the cvar at each draw, so the row is live.
    NativeOnly(Bool("PM_RxDbgBloomScale", "mcla_gpu_bloom_scale", "BLOOM SIZE FIX: ")),
    // The auto-exposure measures the same screen area above a render scale of 1x as at 1x (its sample pass's
    // taps follow the scale). Read at each draw, so the row is live; no change at a render scale of 1x.
    NativeOnly(Bool("PM_RxDbgLumScale", "mcla_gpu_luminance_scale_fix", "EXPOSURE SAMPLE FIX: ")),
    NativeOnly(Bool("PM_RxDbgRoadMirror", "mcla_gpu_road_mirror_blur", "ROAD MIRROR BLUR: ")),
    NativeOnly(Str("PM_RxDbgRainScatter", "mcla_gpu_vol_rain_scatter", "RAIN HEADLIGHT SCATTER FIX: ",
                   kOffOnTextVals, kOffOnNames, Len(kOffOnTextVals))),
    // How hard the UI sharpening works (gpu/ui_sharp.h): the SHARP UI row on GRAPHICS > IMAGE QUALITY turns it on and off (mcla_ui_sharp, on by default,
    // and SHARP MINIMAP is mcla_ui_minimap_scale); this is the strength for tuning, 1 the default, 2 a harder alpha edge. Read at each UI draw, so live.
    NativeOnly(Dbl("PM_RxDbgUiSharp", "mcla_ui_sharp_strength", "UI SHARP STRENGTH: ",
                   kUiSharpVals, Len(kUiSharpVals), "%g", "", "NONE")),
    // The chrome of the cars (the tailpipe tips, badges and trim) is not lit by what the car's own body covers: short rays through the car's picture of the frame
    // before (the ray traced one where the card can trace) darken it under the bumper. Off = the game's own chrome, which glows there. The variant is chosen at each
    // draw (pipelines.cpp WantedFeatures), so the row is live; the first draw after turning it on builds the shader (a short stutter).
    NativeOnly(Bool("PM_RxDbgCarChrome", "mcla_gpu_car_chrome_occlusion", "CAR CHROME FIX: ")),
    // The sampling noise of the ambient occlusion, the bounce light and the contact shadows is a blue noise tile (gpu/blue_noise.h): the first version's interleaved gradient noise
    // is a diagonal lattice, and what the blur and the history leave of it shows as thin diagonal lines on roads and kerbs. Off = the first version's noise. Read at each draw, so live.
    NativeOnly(Bool("PM_RxDbgAoBlue", "mcla_gpu_ao_blue_noise", "BLUE NOISE AO: ")),
    // The other stochastic passes (the ray traced car occlusion and reflection cones, the sun shafts, the fog, the sun shadow filter, the city reflections) draw their per-pixel noise from the blue noise tile
    // stepped along the R2 sequence every frame (gpu/hlsl/blue_noise_frame.hlsli); the first versions' interleaved gradient noise is a lattice. Off = the first versions' noise. Read at each draw, so live.
    NativeOnly(Bool("PM_RxDbgNoiseBlue", "mcla_gpu_noise_blue", "BLUE NOISE EFFECTS: ")),
    // The reflections' ray noise is a blue noise tile stepped along the R2 sequence every frame (gpu/blue_noise.h, hlsl/ssr_common.hlsli): the first version's interleaved gradient noise slid
    // across the picture and read as stripes crawling over a puddle. Off = the first version's noise. Read at each frame, so live.
    NativeOnly(Bool("PM_RxDbgSsrBlue", "mcla_gpu_ssr_blue_noise", "BLUE NOISE REFLECTIONS: ")),
    // A scene the harness holds still carries one game frame number in every frame: with this on the noise index of every stochastic effect also counts the frames it has been held (gpu/scene_noise.h
    // NoiseIndex), so the noise keeps varying and the history averages it. Off = the scene's own number alone. Read at each frame, so live.
    NativeOnly(Bool("PM_RxDbgNoiseHeld", "mcla_gpu_noise_held", "NOISE IN HELD SCENES: ")),
    // Without a temporal upscaler (plain MSAA, the default) the contact shadows, the ray traced sun rays, the sun shafts and the car reflection cone used to hold one noise pattern; with this on their noise changes every
    // frame like the other effects' and each resolves it with a history of its own (gpu/noise_resolve.h). Off = the fixed pattern. Read at each frame, so live.
    NativeOnly(Bool("PM_RxDbgNoiseResolve", "mcla_gpu_noise_resolve_no_upscaler", "NOISE RESOLVE, NO UPSCALER: ")),
    // The reflections' accumulation averages the trace's 3x3 of one surface and keeps a bright reflection through a frame whose rays all missed (hlsl/ssr_temporal_ps.hlsl): a lamp's or a tail light's
    // reflection flickered with the sparse hits. Off = the first version's resolve (the centre pixel alone, the clip whole). Read at each frame, so live.
    NativeOnly(Bool("PM_RxDbgSsrResolve", "mcla_gpu_ssr_resolve", "SPATIAL RESOLVE REFLECTIONS: ")),
    NativeOnly(Bool("PM_RxDbgSsrSparkleResolve", "mcla_gpu_ssr_sparkle_resolve", "REFLECTION SPARKLE FIX: ")),
    NativeOnly(Bool("PM_RxDbgRtaoSpatialResolve", "mcla_gpu_rtao_spatial_resolve", "RT AO SPATIAL RESOLVE: ")),
    NativeOnly(Bool("PM_RxDbgCarRtPaintResolve", "mcla_gpu_car_selfrefl_rt_resolve", "RT PAINT RESOLVE: ")),
    // Each live row controls whether that group of local lights contributes to ray-traced bounce.
    NativeOnly(Bool("PM_RxDbgGiBounceHeadlights", "mcla_gpu_gi_bounce_headlights", "RT BOUNCE HEADLIGHTS: ")),
    NativeOnly(Bool("PM_RxDbgGiBounceNeon", "mcla_gpu_gi_bounce_neon", "RT BOUNCE NEON: ")),
    NativeOnly(Bool("PM_RxDbgGiBounceRear", "mcla_gpu_gi_bounce_rear", "RT BOUNCE REAR LAMPS: ")),
    NativeOnly(Bool("PM_RxDbgGiBounceOther", "mcla_gpu_gi_bounce_other", "RT BOUNCE OTHER: ")),
    // The ray traced bounce light's probes trace the city only, so a camera inside a roofed car (the cockpit) would light the cabin's own surfaces (the driver, the dash, the wheel, the seats) with the street's
    // irradiance as if the car had no roof; with this on (the default) their share is cut to 30%, the glass's share, while the camera is in the car (gpu/gi_cabin_rules.h). Off = the field's light as
    // it was: the A/B of the cockpit pictures. Read at each frame, so live.
    NativeOnly(Bool("PM_RxDbgGiCabin", "mcla_gpu_gi_cabin", "CABIN BOUNCE SHIELD: ")),
    NativeOnly(Dbl("PM_RxDbgGiDaylight", "mcla_gpu_rt_gi_daylight_recovery", "RT BOUNCE DAYLIGHT RECOVERY: ",
                   kGiDaylightRecovery, Len(kGiDaylightRecovery), "%g", "", "UNITS ONLY")),
};
#endif

// PERFORMANCE: the switches that trade frame pacing, CPU time and picture for speed, and that have no row
// in the normal menus. TREE IMPOSTORS and SCREEN BLUR
//
// (perf_no_impostors, perf_no_fullscreen_blur) are read once at start, so they are launch arguments,
// not rows. CHEAP CAR SHADOW (perf_fast_vehicle_shadows) is here since the game was found to read its
// switch at every car shadow draw (render_phases.cpp).
const ItemDef kDebugPerformanceItems[] = {
#if defined(LARECOMP_HAS_GPU) && defined(_WIN32)
    NativeOnly(Bool("PM_RxDbgCrossAdapterPresent", "mcla_gpu_cross_adapter_present",
                    "CROSS-ADAPTER PRESENT FIX: ")),
#endif
    // The Plume renderer's frame pacing (frame_pacing.cpp); the cvar is 0 or 1.
    NativeOnly(Str("PM_RxDbgFramePacing", "frame_pacing",   "FRAME PACING: ",
                   kOffOnVals, kOffOnNames, Len(kOffOnVals))),
    NativeOnly(Bool("PM_RxDbgPacingRecovery", "frame_pacing_recovery", "FRAME PACING RECOVERY: ")),
    NativeOnly(Bool("PM_RxDbgPacingCarryMiss", "frame_pacing_carry_missed_refresh", "HOLD AFTER A MISSED REFRESH: ")),
    Bool("PM_RxDbgPaceSwap",   "pace_at_swap",           "PACE AT PRESENTATION: "),
    // Patch_FenceSpinThrottle, live: the hook reads the cvar on every call, so the next fence poll
    // already sees a change made here. Whether it helps or hurts depends on the host CPU, not on the
    // game. It replaces the guest's fence-poll pause with YieldProcessor plus a SwitchToThread every
    // 16th call, and the guest reaches that poll about 271k times per frame. Measured on an 8C/16T with
    // three threads near 100%: 644k SwitchToThread a second costing 10 ms/s in total, because with cores
    // to spare each one returns without switching -- no gain, no loss. On a machine with fewer cores
    // those same calls switch for real and the poll thread pays microseconds each time, so ON can cost
    // far more than it saves. Leave it ON, turn it OFF if the game stutters.
    Bool("PM_RxDbgFenceSpin",  "fence_spin_throttle",    "FENCE SPIN YIELD: "),
    Bool("PM_RxDbgLimitSpin",  "frame_limit_spin",       "FPS LIMIT SPIN: "),
    NativeOnly(Str("PM_RxDbgRenderWait", "render_wait_mode", "RENDER THREAD WAIT: ",
                   kRenderWaitVals, kRenderWaitNames, Len(kRenderWaitVals))),
    NativeOnly(Bool("PM_RxDbgUnusedRt", "mcla_gpu_gate_unused_rt_scene", "GATE UNUSED RT SCENE: ")),
    NativeOnly(Bool("PM_RxDbgIdentityBloom", "mcla_gpu_skip_identity_bloom", "SKIP 1X BLOOM VARIANT: ")),
#if defined(_WIN32)
    NativeOnly(Bool("PM_RxDbgVkPresentPacing", "mcla_gpu_vk_present_pacing", "VULKAN PRESENT PACING: ")),
#endif
    NativeOnly(Bool("PM_RxDbgCityCompact", "mcla_gpu_city_rt_compaction", "CITY RT COMPACTION: ")),
    NativeOnly(Bool("PM_RxDbgTlasReuse", "mcla_gpu_rt_tlas_reuse", "RT TOP LEVEL REUSE: ")),
    NativeOnly(Bool("PM_RxDbgTlasFastBuild", "mcla_gpu_rt_tlas_fast_build", "RT TOP LEVEL FAST BUILD: ")),
    Bool("PM_RxDbgPumpWake",   "pump_wake_on_demand",    "FRAME PACING WAKE: "),
    // CHECK: flipped on after the game made its surfaces, are they past the 2048 EDRAM tiles
    // Patch_EdramLimit lets through only while this is on (graphics.cpp)? A live ON may misbehave.
    Bool("PM_RxDbgSingleTile", "single_tile",            "SINGLE TILE: "),
    Str ("PM_RxDbgShadowBits", "perf_shadow_phase_bits", "SHADOW PHASES: ",
         kShadowBitVals, kShadowBitNames, Len(kShadowBitVals)),
    // Live: the game reads the switch each time it draws a car into a shadow pass (the daylight
    // cascades), and the dev-option node is kept equal to the cvar every frame. Nothing changes at night.
    Bool("PM_RxDbgCarShadow",  "perf_fast_vehicle_shadows", "CHEAP CAR SHADOW: "),
    // The cvar is live; the prop parse it skips runs when a district loads.
    Bool("PM_RxDbgNoTrees",    "perf_no_trees",          "FOLIAGE: ", true, " (ON RELOAD)"),
    Dbl ("PM_RxDbgBreakFps",   "breaking_frame_rate_limit", "BREAK FPS FLOOR: ",
         kBreakFpsVals, Len(kBreakFpsVals), "%g", "", "STOCK"),
    // The switches of the stutter work and the pause effects: they were on FIXES and PICTURE FIXES, which they took over their 24 rows (a page that is over does not open).
    NativeOnly(Bool("PM_RxDbgPipelineWarm", "mcla_gpu_pipeline_warm", "PIPELINE WARMUP: ")),
    NativeOnly(Bool("PM_RxDbgCityRtBudget", "mcla_gpu_city_rt_build_budget", "CITY RT BUILD BUDGET: ")),
    NativeOnly(Bool("PM_RxDbgPauseFx", "mcla_gpu_pause_world_fx", "PAUSE AND PHOTO FX: ")),
};

// RENDERING: the Plume renderer's debug views and logs, and the picture's shape.
const ItemDef kDebugRenderingItems[] = {
#if defined(LARECOMP_HAS_GPU)
    // RENDERER: NATIVE (LARecomp's own, Plume), XENIA D3D12 or XENIA VULKAN (the SDK's Xenia GPU, which stays in the program as a hidden
    // fallback: if the native renderer will not run on a PC, this is how a tester or a player who was told to gets the game going; the
    // launcher and the normal menus do not offer it). The choice is gpu.driver, which is read at start: the row HOLDS it, the next save
    // writes it to larecomp.toml (the one debug row that is kept) and leaving the menu offers RESTART NOW. Both renderers list it. Grey
    // while a command line option or an environment variable sets gpu.driver (it beats the file). Its words are pause_menu.cpp's
    // (ui_rules.toml); the driver aliases are in gpu/renderer_choice.h.
#if !defined(LARECOMP_MAC_NATIVE_ONLY)
    Str("PM_RxDbgRenderer", "gpu.driver", "RENDERER: ", nullptr, nullptr, 0),
#endif
    NativeOnly(Str("PM_RxDbgAoView",     "mcla_gpu_ao_view",       "AO VIEW: ",
                   kAoViewVals, kAoViewNames, Len(kAoViewVals))),
    NativeOnly(Dbl("PM_RxDbgAoHistory",  "mcla_gpu_ao_history",    "AO HISTORY: ",
                   kAoHistoryVals, Len(kAoHistoryVals), "%g")),
    NativeOnly(Dbl("PM_RxDbgAoFade",     "mcla_gpu_ao_fade_end",   "AO FADE END: ",
                   kAoFadeEndVals, Len(kAoFadeEndVals), "%g")),
    NativeOnly(Str("PM_RxDbgHdrView",    "mcla_gpu_hdr_layers_view", "HDR LAYERS VIEW: ",
                   kHdrViewVals, kHdrViewNames, Len(kHdrViewVals))),
    // The deferred local light pass (gpu/local_lights.h) adds one draw per light using the G-buffer planes. The planes are requested while
    // a consumer needs them (gbuffer_rules.h AutoPlanes). The local-light pass is off by default and exposed through the debug menu. It lights the game's lamps and the
    // cars' lights. The settings apply live. With SOURCES at NONE the pass draws nothing.
    // The SOURCES row writes the selected value as an integer.
    NativeOnly(Bool("PM_RxDbgLocalLights", "mcla_gpu_local_lights", "LOCAL LIGHT PASS: ")),
    NativeOnly(Str("PM_RxDbgLocalSrc",   "mcla_gpu_local_lights_sources", "LIGHT PASS SOURCES: ",
                   kLocalLightSourceVals, kLocalLightSourceNames, Len(kLocalLightSourceVals))),
    // The headlight route applies live. FORWARD uses the forward variant. PASS disables that variant for draws the deferred pass covers and
    // lights the same cars' headlights in the deferred pass with their shadows (it also reaches what the variant leaves out: the cars' paint, the pedestrians, the interiors; the pass runs for it
    // whatever LOCAL LIGHT PASS says and needs HEADLIGHTS on), BOTH lights twice. The words are the cvar's, written as the other word rows do.
    NativeOnly(Str("PM_RxDbgHeadlightVia", "mcla_gpu_headlight_pass", "HEADLIGHTS VIA: ",
                   kHeadlightRouteVals, kHeadlightRouteNames, Len(kHeadlightRouteVals))),
    // The headlight route PASS keeps the lit shaders' forward headlight on the draws the deferred pass does not light: the neon, the store sign and the lamp glass (the pass skips them as emissive),
    // a draw with no planes, a draw that clears them; the draws the pass does light drop it, so a pixel is lit once. Off = the route's first version: those draws get no headlight. Read at each
    // draw. This applies live in PASS. FORWARD and BOTH ignore the switch.
    NativeOnly(Bool("PM_RxDbgHeadlightKeep", "mcla_gpu_headlight_pass_keep_forward", "PASS FORWARD HEADLIGHT: ")),
    // The neon underglow's light in the pass (live): its multiplier, for the pictures that set its strength by eye against the game's own underglow light. The player's row is NEON LIGHT
    // on GRAPHICS > LIGHTING AND SHADOWS; this one is a debug lever like the cars' gain of the light pass.
    NativeOnly(Dbl("PM_RxDbgNeonGain",   "mcla_gpu_neon_light_gain", "NEON LIGHT GAIN: ",
                   kNeonGainVals, Len(kNeonGainVals), "%g")),
    // (live): the neon light's reach scale, and the A/B of the retune itself (OFF is the look before it: the game's HDR colour as the light, the plateau law, a hard cut at 6 / 7 / 8 m).
    NativeOnly(Dbl("PM_RxDbgNeonReach",  "mcla_gpu_neon_light_reach", "NEON LIGHT REACH: ",
                   kNeonReachVals, Len(kNeonReachVals), "%g")),
    NativeOnly(Bool("PM_RxDbgNeonTuned", "mcla_gpu_neon_light_tuned", "NEON LIGHT TUNED: ")),
    // The neon's contact term (live): ON shuts a neon light out of the car's own panels (the other car's vents, lip and cabin), OFF is the law's N.L alone: the A/B of the pictures.
    NativeOnly(Bool("PM_RxDbgNeonContact", "mcla_gpu_neon_contact", "NEON CONTACT: ")),
    // The glow of street lamps (halo and star): the game's one depth test at the glow's centre (GAME), or the
    // share of 24 tests on a small disc (SOFT: it fades at an edge instead of popping). The renderer reads the
    // cvar at each draw, so the row is live; the first time SOFT shows, the shaders are built.
    NativeOnly(Str("PM_RxDbgGlowVis",    "mcla_gpu_glow_visibility", "GLOW VISIBILITY: ",
                   kGlowVisibilityVals, kGlowVisibilityNames, Len(kGlowVisibilityVals))),
    // The upscalers' A/B levers (a shimmer on fine detail at a low base resolution): the extra texture
    // detail bias, the masks, and MSAA under the upscaler.
    NativeOnly(Dbl("PM_RxDbgUpMipBias",  "mcla_gpu_scene_extra_bias", "UPSCALER MIP BIAS: ",
                   kMipBiasVals, Len(kMipBiasVals), "%g")),
    NativeOnly(Bool("PM_RxDbgUpMasks",   "mcla_gpu_upscaler_masks", "UPSCALER MASKS: ")),
    NativeOnly(Bool("PM_RxDbgUpMsaa",    "mcla_gpu_msaa_with_upscaler", "MSAA WITH UPSCALER: ")),
    // The static-scene flicker levers (FSR's own tuning constants, mcla_gpu_fsr_velocity_factor and the two
    // after it, are cvars only): no jitter at all, FSR's own debug views, and the post chain on the
    // upscaled picture at the output's size.
    NativeOnly(Bool("PM_RxDbgUpZeroJit", "mcla_gpu_upscaler_zero_jitter", "UPSCALER NO JITTER: ")),
    NativeOnly(Bool("PM_RxDbgFsrView",   "mcla_gpu_fsr_debug_view", "FSR DEBUG VIEW: ")),
    NativeOnly(Bool("PM_RxDbgPostOut",   "mcla_gpu_upscaler_post_reads_output",
                    "POST CHAIN ON UPSCALED: ")),
    // The rear-view mirror draws stay out of the main view's per-draw effects (gpu/mirror_draws.h). The
    // scene line of the log counts them either way ("mirror: N draws/frame").
    NativeOnly(Bool("PM_RxDbgMirClass",  "mcla_gpu_mirror_class",  "MIRROR DRAW CLASS: ")),
    NativeOnly(Bool("PM_RxDbgMarkers",   "mcla_gpu_perf_markers",  "PERF MARKERS: ")),
    NativeOnly(Str("PM_RxDbgMarkerLvl",  "mcla_gpu_perf_markers_level", "PERF MARKERS LEVEL: ",
                   kMarkerLevelVals, kMarkerLevelNames, Len(kMarkerLevelVals))),
    // Live: Renderer::ExecutePresent asks FrameGeneration::WantsVsync at every present (the same SetVsync that follows mcla_gpu_vsync), so a
    // change reaches the swap chain at the next frame: Direct3D 12 reads it in the present call, Vulkan changes its present mode with
    // the chain's next rebuild. It said "(ON NEXT USE)" before: that was the old reading of the setting, which only the log line at start-up still does.
    // CHECK: with frame generation on, a flip shows in the PRESENT line of the frame log (immediate against FIFO) within a second, no restart of frame generation.
    NativeOnly(Bool("PM_RxDbgFgTearing", "mcla_gpu_frame_generation_tearing", "FRAME GEN TEARING: ")),
#endif
    // The SDK's vsync on the Xenia renderer: it sets the guest's vblank interval (the game then paces
    // to it, about 30 % slower) but does not stop tearing, and the start-up flags set it again at every
    // start; a test switch, not a player setting.
    XeniaOnly(Bool("PM_RxDbgXeVsync", "vsync", "XENIA VSYNC: ")),
};

// CAMERA: the developer free camera, the free-look collision test and the camera diagnostics.
const ItemDef kDebugCameraItems[] = {
    Str ("PM_RxDbgFreecam",   "debug_cam",              "FREECAM: ",
         kFreecamVals, kFreecamNames, Len(kFreecamVals)),
    Dbl ("PM_RxDbgCamSpeed",  "debug_cam_speed",        "CAM SPEED: ", kCamSpeedVals,
         Len(kCamSpeedVals), "%g"),
    Dbl ("PM_RxDbgCamSens",   "debug_cam_sens",         "FREECAM SENS: ", kCamSensVals,
         Len(kCamSensVals), "%g"),
    Bool("PM_RxDbgCamMouse",  "debug_cam_mouse",        "FREECAM MOUSE: "),
    Bool("PM_RxDbgCamCollide", "cam_freelook_collide",  "CAMERA COLLISION: "),
    Bool("PM_RxDbgCamFlip",   "cam_freelook_cs_invert", "COLLISION FLIP: "),
    Bool("PM_RxDbgCamTrace",  "cam_trace",              "CAM TRACE: "),
    Bool("PM_RxDbgMenuCamLock", "menu_cam_lock",        "MENU CAM LOCK: "),
    Dbl ("PM_RxDbgMenuCamSlot", "menu_cam_slot",        "MENU CAM SLOT: ", kMenuCamSlots.v, 64,
         "%g"),
#if defined(LARECOMP_HAS_GPU)
    NativeOnly(Bool("PM_RxDbgSsgiCabinSamples", "mcla_gpu_ssgi_cabin_samples", "COCKPIT BOUNCE SAMPLES: ")),
    NativeOnly(Bool("PM_RxDbgRtaoCabinGuide", "mcla_gpu_rtao_cabin_guide", "COCKPIT RT AO GUIDE: ")),
    NativeOnly(Bool("PM_RxDbgGiCabinRig", "mcla_gpu_gi_cabin_rig", "RT GI SHIELD COCKPIT ONLY: ")),
#endif
    // Each rear-view mirror option requires Gameplay > Camera > Rear View. Its first value leaves the mirror unchanged.
    // Camera: the mirror's field of view scaled down and its far plane pulled in; the city's detail radius while the mirror draws; the racers' number and model level
    // (they need CARS IN REAR VIEW); every Nth frame (a held frame shows the main view in the rectangle until the host keeps the picture). The cost chain's "cheap" tier
    // has an arm for each. The host side (MIRROR DRAW CLASS) is on the RENDERING page.
    Dbl ("PM_RxDbgRvFov",     "rearview_fov_scale",     "REAR VIEW FOV X: ", kRearFovVals, Len(kRearFovVals), "%g"),
    Bool("PM_RxDbgRvInterior", "rearview_interior", "CABIN MIRROR: "),
    Bool("PM_RxDbgRvHideInterior", "rearview_hide_with_interior", "HIDE HUD WITH CABIN MIRROR: "),
    Dbl ("PM_RxDbgRvFar",     "rearview_far",           "REAR VIEW FAR: ", kRearFarVals, Len(kRearFarVals), "%g", " M", "OFF"),
    Dbl ("PM_RxDbgRvCity",    "rearview_lod_distance",  "REAR VIEW CITY: ", kRearCityVals, Len(kRearCityVals), "%g", " M", "OFF"),
    Str ("PM_RxDbgRvCarsMax", "rearview_cars_max",      "REAR VIEW CARS: ", kRearCarsMaxVals, kRearCarsMaxNames, Len(kRearCarsMaxVals)),
    Str ("PM_RxDbgRvCarsLvl", "rearview_cars_lod",      "REAR VIEW MODELS: ", kRearCarsLevelVals, kRearCarsLevelNames, Len(kRearCarsLevelVals)),
    Str ("PM_RxDbgRvEvery",   "rearview_every",         "REAR VIEW RATE: ", kRearEveryVals, kRearEveryNames, Len(kRearEveryVals)),
};

// TOOLS: the modder's texture tools, the panels, a leftover test button, the trailer toolkit's HUD fade.
const ItemDef kDebugToolsItems[] = {
#if defined(LARECOMP_HAS_GPU)
    NativeOnly(Action("PM_RxDbgTexDump",   kActionDumpTextures)),
    NativeOnly(Action("PM_RxDbgTexReload", kActionReloadTextures)),
    NativeOnly(Bool("PM_RxDbgTexDumpAll",  "mcla_gpu_texture_dump", "DUMP ALL TEXTURES: ")),
#endif
    // The game's own TestMovie button on the pause screen (pause_menu.cpp Hook_EnablePMTeste).
    Bool("PM_RxDbgTestMovie", "show_test_movie", "TEST MOVIE BUTTON: "),
    // Capture mode (src/mc_engine/cinematic/capture_mode.h): the game steps by exactly 1 / this many frames a second whatever a frame takes
    // to render (the FPS limit, the step cap and frame pacing stand aside). No take and no frame gate: the world runs fast or slow.
    Dbl("PM_RxDbgFixedStep", "mcla_fixed_step_fps", "FIXED STEP: ", kFixedStepVals, Len(kFixedStepVals), "%g", "", "OFF"),
#if defined(LARECOMP_HAS_GPU)
    // A take: the fixed step at this rate, every frame read back and the game held at the frame gate until it is. It makes a take
    // folder under mcla_capture_dir (mcla_capture_out names one exactly); the sink is mcla_capture_sink (none until set).
    // A scene's capture key does the same.
    NativeOnly(Dbl("PM_RxDbgCapture", "mcla_capture_fps", "CAPTURE FPS: ", kCaptureFpsVals, Len(kCaptureFpsVals), "%g", "", "OFF")),
#endif
    // The trailer toolkit's free camera and flight recorder (cinematic/freecam.h): the pad flies the camera and the game gets no pad input
    // but Start, so close this menu to fly; Back + A on the pad records too. The file name is mcla_freecam_out.
    Bool("PM_RxDbgFlyCam",    "mcla_freecam",        "TRAILER FREE CAMERA: "),
    Bool("PM_RxDbgFlyRec",    "mcla_freecam_record", "RECORD FLIGHT: "),
    // The Director's panel (ui/director_panel.h): the timeline, the camera keys by framing, the rigs, the cars and the routes over the picture, every action a command of
    // the Director and a line of the scene file. Close this menu to use it; Ctrl+F12 flips it too (ui.bind.mcla_director). It switches the Director on itself.
    Bool("PM_RxDbgDirPanel",  "mcla_director_panel", "DIRECTOR PANEL: "),
    Action("PM_RxDbgOpenF4",     kActionDebugOpenSettings),
    Action("PM_RxDbgTelemetry",  kActionDebugTelemetry),
    Bool("PM_RxDbgSquash",       "squash_stretch", "SQUASH AND STRETCH: "),
    Bool("PM_RxDbgSteering",    "steering_trace", "STEERING TRACE: "),
    Bool("PM_RxDbgSteerFix",    "steering_precision", "STEERING PRECISION: "),
#if defined(LARECOMP_HAS_GPU)
    // The game's own UI (HUD, map, phone, prompts, gamertags, world icons) faded in the picture; the
    // pause menu, this menu and the F3 card are never faded, so the effect shows once the menu is
    // closed. Applies to the next frame and costs nothing at 1 (src/gpu/ui_fade.h).
    NativeOnly(Dbl("PM_RxDbgHudAlpha", "mcla_cin_hud_alpha", "HUD ALPHA: ", kHudAlphaVals,
                   Len(kHudAlphaVals), "%g")),
#endif
};

// LOGGING: log switches and the GPU crash diagnostics choice. The latter needs
// a launch argument (INFO > COPY LAUNCH ARGS), since DRED is set before device creation.
const ItemDef kDebugLoggingItems[] = {
    Bool("PM_RxDbgUiColorLog",  "ui_color_log",          "UI COLOR LOG: "),
    Bool("PM_RxDbgMapMouseLog", "map_mouse_diag",        "MAP MOUSE DIAG: "),
    Bool("PM_RxDbgSlipLog",     "trigger_slip_log",      "TRIGGER SLIP LOG: "),
    Bool("PM_RxDbgPadPath",     "dualsense_path_diag",   "DUALSENSE PATH DIAG: "),
    Bool("PM_RxDbgWheelTrace",  "wheel_trace",           "WHEEL TRACE: "),
    Bool("PM_RxDbgFfbTrace",    "wheel_ffb_trace",       "WHEEL FFB TRACE: "),
    Bool("PM_RxDbgRearDiag",    "rearview_diag",         "REARVIEW DIAG: "),
    Bool("PM_RxDbgMusicLog",    "music_bank_log",        "MUSIC BANK LOG: "),
    Bool("PM_RxDbgLzxStats",    "lzx_stats",             "LZX STATS: "),
    Bool("PM_RxDbgWarpTrace",   "warp_transition_trace", "WARP TRACE: "),
    Bool("PM_RxDbgCutProbe",    "cutscene_probe_log",    "CUTSCENE PROBE LOG: "),
    Bool("PM_RxDbgPhotoTrace",  "photo_ui_trace",        "PHOTO UI TRACE: "),
    Bool("PM_RxDbgOnlineDiag",  "online_diag",           "ONLINE DIAG: "),
    Bool("PM_RxDbgLbDiag",      "leaderboards_diag",     "LEADERBOARDS DIAG: "),
    Bool("PM_RxDbgRmrDiag",     "rmr_diag",              "RMR DIAG: "),
    Bool("PM_RxDbgLowCpuProbe", "lowcpu_probe",          "LOW CPU PROBE: "),
    Bool("PM_RxDbgGuestTiming", "mcla_guest_timing",     "GUEST TIMING: "),
#if defined(LARECOMP_HAS_GPU)
    NativeOnly(Str("PM_RxDbgCrashDiag", "mcla_gpu_crash_diag", "GPU CRASH DIAG (RESTART): ",
                   kCrashDiagVals, kCrashDiagNames, Len(kCrashDiagVals))),
#if defined(_WIN32)
    NativeOnly(Bool("PM_RxDbgRemoveGpu", "mcla_gpu_force_device_removal", "FORCE D3D12 REMOVAL: ")),
#endif
    // Every 600 frames, the textures the HUD and menus read (what UI SHARPEN is tuned from).
    NativeOnly(Bool("PM_RxDbgUiSharpCensus", "mcla_ui_sharp_census", "UI SHARPEN CENSUS: ")),
    NativeOnly(Bool("PM_RxDbgCpuTiming", "mcla_gpu_cpu_timing", "CPU TIMING: ")),
    // The renderer's periodic logs (ghost frames, the process's memory, video memory): one block every N frames, OFF by default.
    NativeOnly(Dbl("PM_RxDbgGhostLog",   "mcla_gpu_ghost_log_interval", "GHOST LOG EVERY: ",
                   kGhostLogVals, Len(kGhostLogVals), "%g", "", "OFF")),
    NativeOnly(Dbl("PM_RxDbgMemLog",     "mcla_gpu_process_memory_log", "MEMORY LOG EVERY: ",
                   kMemoryLogVals, Len(kMemoryLogVals), "%g", "", "OFF")),
    NativeOnly(Dbl("PM_RxDbgVramLog",    "mcla_gpu_vram_log",      "VRAM LOG EVERY: ",
                   kVramLogVals, Len(kVramLogVals), "%g", "", "OFF")),
#endif
};

// INFO: what differs from the defaults, and the way back.
const ItemDef kDebugInfoItems[] = {
    Action("PM_RxDbgShowChanged", kActionDebugShowChanged),
    Action("PM_RxDbgCopyArgs",    kActionDebugCopyArgs),
    Action("PM_RxDbgInfoReset",   kActionDebugReset),
};

template <std::size_t N>
const ItemDef* Rows(const ItemDef (&table)[N], int& count) {
    count = int(N);
    return table;
}

// ── The actions ────────────────────────────────────────────────────────
//
// All of this runs on the guest thread (the menu's), so the state below needs no lock.

using Clock = std::chrono::steady_clock;

// The short answer an action row shows after a click ("COPIED (3)"), for a moment.
constexpr std::chrono::milliseconds kAnswerTime{2500};
struct RowAnswer {
    ActionId id = ActionId(0);
    std::string text;
    Clock::time_point until{};
};
RowAnswer& g_answer = larecomp::Leak<RowAnswer>();

void Answer(ActionId id, std::string text) {
    g_answer.id = id;
    g_answer.text = std::move(text);
    g_answer.until = Clock::now() + kAnswerTime;
}

// How many debug settings are not at their default. The row asks on every draw, and the count walks
// the whole cvar registry, so it is taken at most twice a second.
// CHECK: the walk is cheap enough (about 600 cvars) that this throttle is all it needs.
constexpr std::chrono::milliseconds kCountEvery{500};
std::size_t g_changed_count = 0;
Clock::time_point g_changed_at{};
bool g_changed_valid = false;

std::size_t ChangedCount() {
    const Clock::time_point now = Clock::now();
    if (!g_changed_valid || now - g_changed_at >= kCountEvery) {
        g_changed_count = larecomp::NonDefaultDebugCvars().size();
        g_changed_at = now;
        g_changed_valid = true;
    }
    return g_changed_count;
}

void ForgetChangedCount() { g_changed_valid = false; }

// The key a bind is on, for the label: "F4" unless it was rebound. Only A-Z, 0-9, space and '+'.
std::string BindKeyLabel(const char* bind_cvar, const char* fallback) {
    const std::string key = larecomp::cvar::GetFlagByName(bind_cvar);
    std::string out;
    for (const char c : key) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u))
            out += char(std::toupper(u));
        else if (c == '+' || c == ' ')
            out += c;
    }
    return out.empty() ? std::string(fallback) : out;
}

// The text of one `--name=value` argument: the value is quoted when it has anything but plain
// characters in it.
std::string QuoteArgument(const std::string& value) {
    const bool plain = std::all_of(value.begin(), value.end(), [](char c) {
        const unsigned char u = static_cast<unsigned char>(c);
        return std::isalnum(u) || c == '_' || c == '.' || c == '-' || c == '+' || c == ':' ||
               c == '/' || c == '\\';
    });
    if (plain) return value;
    std::string out = "\"";
    for (const char c : value) {
        if (c == '"') out += '\\';
        out += c;
    }
    out += '"';
    return out;
}

// `--debug_menu` then `--name=value` for every debug setting that is not at its default, whichever way
// it got there: the line that brings a run back to this state (a bug report, a shortcut). A setting
// whose value is empty is left out and counted in `skipped`: the game drops its whole command line for
// an empty `--name=`.
std::string LaunchArguments(int& used, int& skipped) {
    std::string line = "--debug_menu";
    used = 0;
    skipped = 0;
    for (const larecomp::DebugCvarChange& change : larecomp::NonDefaultDebugCvars()) {
        if (change.value.empty()) {
            ++skipped;
            continue;
        }
        line += " --" + change.name + "=" + QuoteArgument(change.value);
        ++used;
    }
    return line;
}

// CHECK: Windows only, and from the guest thread (the clipboard has no owner window here, so it is
// handed the data at once). Elsewhere the line is in the log only.
bool CopyToClipboard(const std::string& text) {
#if defined(_WIN32)
    const int wide_count = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (wide_count <= 0) return false;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, SIZE_T(wide_count) * sizeof(wchar_t));
    if (!mem) return false;
    void* locked = GlobalLock(mem);
    if (!locked) {
        GlobalFree(mem);
        return false;
    }
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, static_cast<wchar_t*>(locked), wide_count);
    GlobalUnlock(mem);
    if (!OpenClipboard(nullptr)) {
        GlobalFree(mem);
        return false;
    }
    EmptyClipboard();
    const bool ok = SetClipboardData(CF_UNICODETEXT, mem) != nullptr;
    CloseClipboard();
    if (!ok) GlobalFree(mem);  // the clipboard owns the memory only once it took it
    return ok;
#else
    (void)text;
    return false;
#endif
}

void ShowChanged() {
    const std::vector<larecomp::DebugCvarChange> changes = larecomp::NonDefaultDebugCvars();
    if (changes.empty()) {
        REXLOG_INFO("[settings] no debug setting is different from its default");
    } else {
        REXLOG_INFO("[settings] {} debug setting(s) are not at their default:", changes.size());
        for (const larecomp::DebugCvarChange& change : changes) {
            REXLOG_INFO("[settings] {} = {} ({})", change.name, change.value,
                        larecomp::CvarSourceName(change.source));
        }
    }
    ForgetChangedCount();
    Answer(kActionDebugShowChanged, "IN THE LOG (" + std::to_string(changes.size()) + ")");
}

void CopyArguments() {
    int used = 0;
    int skipped = 0;
    const std::string line = LaunchArguments(used, skipped);
    REXLOG_INFO("[debug] launch arguments for this state: {}", line);
    if (skipped > 0) {
        REXLOG_WARN("[debug] {} setting(s) with an empty value are left out of the arguments: "
                    "an empty --name= makes the game drop its whole command line",
                    skipped);
    }
    const bool ok = CopyToClipboard(line);
    if (!ok) REXLOG_WARN("[debug] the launch arguments could not be put on the clipboard");
    Answer(kActionDebugCopyArgs,
           ok ? "COPIED (" + std::to_string(used) + ")" : std::string("NOT COPIED, SEE THE LOG"));
}

// Every debug setting that is not at its default goes back to it, whichever way it got there (this
// session, the command line, larecomp.toml): this session only, the file is not touched. Left alone:
// debug_menu itself (NonDefaultDebugCvars does not list it) and any setting that is only read at start,
// which a live write would not change (or would change under the code that read it).
// The value is written through SetFlagByName so the cvar's change callback runs (aspect_ratio, hud_width
// follow their cvar through one; ResetToDefault, which writes the storage directly, would leave them on
// the old value), then ResetToDefault puts the cvar's source back to "default".
void ResetDebugSettings() {
    int reset = 0;
    int skipped = 0;
    for (const larecomp::DebugCvarChange& change : larecomp::NonDefaultDebugCvars()) {
        if (change.name == "debug_menu") continue;
        const larecomp::cvar::FlagEntry* info = larecomp::cvar::GetFlagInfo(change.name);
        if (!info) continue;
        if (info->lifecycle != larecomp::cvar::Lifecycle::kHotReload) {
            ++skipped;
            REXLOG_INFO("[settings] {} is only read at start: left at {} ({})", change.name,
                        change.value, larecomp::CvarSourceName(change.source));
            continue;
        }
        const std::string default_value = info->default_value;  // the entry may move once we write
        REXLOG_INFO("[settings] {} = {} -> {} (reset)", change.name, change.value, default_value);
        larecomp::cvar::SetFlagByName(change.name, default_value);
        larecomp::cvar::ResetToDefault(change.name);
        ++reset;
    }
    REXLOG_INFO("[debug] {} debug setting(s) reset to their default, {} left (read at start only)",
                reset, skipped);
    ForgetChangedCount();
    Answer(kActionDebugReset, "RESET (" + std::to_string(reset) + ")");
}

// Shows or hides an overlay (LarecompApp::StartOverlays added it as `overlay`: "mcla_settings", "mcla_telemetry"), on the UI thread: the panels are
// ImGui dialogs and are made and drawn there. 0.10 pressed the key the bind was on, so a key the player rebound was followed; the overlay's own
// toggle (IUISystem::ToggleOverlay) is the same thing without the key.
// CHECK: the dialog opens over the pause menu (the menu keeps the pad until it is closed).
void ToggleOverlay(const char* overlay) {
    rex::ui::IUISystem* ui = larecomp::sdk::UI();
    if (!ui || !ui->HasWindow()) {
        REXLOG_WARN("[debug] {} cannot be opened: the game has no window yet", overlay);
        return;
    }
    ui->PostTask([ui, name = std::string(overlay)] { ui->ToggleOverlay(name); });
}

}  // namespace

const ItemDef* DebugHubRows(int& count)         { return Rows(kDebugHubItems, count); }
const ItemDef* DebugFixesRows(int& count)       { return Rows(kDebugFixesItems, count); }
#if defined(LARECOMP_HAS_GPU)
const ItemDef* DebugPictureFixesRows(int& count) { return Rows(kDebugPictureFixesItems, count); }
const ItemDef* DebugRendererFixesRows(int& count) { return Rows(kDebugRendererFixesItems, count); }
const ItemDef* DebugLightingFixesRows(int& count) { return Rows(kDebugLightingFixesItems, count); }
#endif
const ItemDef* DebugPerformanceRows(int& count) { return Rows(kDebugPerformanceItems, count); }
const ItemDef* DebugRenderingRows(int& count)   { return Rows(kDebugRenderingItems, count); }
const ItemDef* DebugCameraRows(int& count)      { return Rows(kDebugCameraItems, count); }
const ItemDef* DebugToolsRows(int& count)       { return Rows(kDebugToolsItems, count); }
const ItemDef* DebugLoggingRows(int& count)     { return Rows(kDebugLoggingItems, count); }
const ItemDef* DebugInfoRows(int& count)        { return Rows(kDebugInfoItems, count); }

std::string DebugActionLabel(ActionId id) {
    if (g_answer.id == id && Clock::now() < g_answer.until) return g_answer.text;
    switch (id) {
    case kActionDebugShowChanged:
        return "SHOW CHANGED SETTINGS (" + std::to_string(ChangedCount()) + ")";
    case kActionDebugCopyArgs:
        return "COPY LAUNCH ARGUMENTS";
    case kActionDebugReset:
        return "RESET DEBUG SETTINGS";
    case kActionDebugOpenSettings:
        return "OPEN SETTINGS PANEL (" + BindKeyLabel("bind_mcla_settings", "F4") + ")";
    case kActionDebugTelemetry:
        return "TELEMETRY CARD (" + BindKeyLabel("bind_mcla_telemetry", "F3") + ")";
    default:
        break;
    }
    return "";
}

void DebugActionRun(ActionId id) {
    switch (id) {
    case kActionDebugShowChanged:    ShowChanged(); break;
    case kActionDebugCopyArgs:       CopyArguments(); break;
    case kActionDebugReset:          ResetDebugSettings(); break;
    case kActionDebugOpenSettings:   ToggleOverlay("mcla_settings"); break;
    case kActionDebugTelemetry:      ToggleOverlay("mcla_telemetry"); break;
    default:                         break;
    }
}

}  // namespace mcla_menu
