#ifndef REXGLUE_HAS_XEO3_TARGET
//
// The trailer toolkit's scene runner. The format, the
// timeline and the clock are in scene.h; what is here is arming, reading the file, and putting the world tracks into the game.
//
// Cvars (all live, all debug-only):
//   mcla_scene           the scene file to run: a full path, or a name that is looked up next to the game and in its
//                        scenes folder (".scene" may be left off). Empty: off and nothing runs. Read again when its time
//                        stamp changes; a reload runs the scene again from its start.
//   mcla_scene_restart   a change of this number runs the scene again from its start (a take, again).
//   mcla_scene_t         0 or more: scene time IS this value on every update (stills, scrubbing); -1: it runs.
//
// Armed, the runner waits until a car is on the road and the ambient manager exists (30 updates in a row), then starts scene
// time at 0. Scene time is the engine timer's UNSCALED frame delta (timer + 0x58), so a time scale track slows the world and
// leaves the scene's own clock alone; it holds while the game is paused. Every update, from Patch_DeltaTimePre on the game thread:
//
//   hour        TimeOfDay_SceneHour (time_of_day.cpp: the scene's own channel, which outranks a menu shot's request,
//               time_of_day_realtime and time_of_day_hold, and which menu_camera.cpp never touches; the hour is pinned before
//               that update's fog is evaluated). Released with a negative hour. The shared TimeOfDay_RequestHour pair was
//               what the first version used: menu_camera.cpp clears it on every gameplay frame, so no hour ever applied.
//   weather     Weather_SceneIndex, the same contract. Released with a negative index.
//   traffic, peds, parked cars
//               AmbientMgr_SetTrafficEnable / SetPedsEnable / SetParkedCarsEnable, the game's own script natives, called through
//               native_call.h: the native stores the enable byte (0x8282A7C8 + 0, 1, 2) and does what a script's call does. The
//               byte is read back to see whether it took; a byte the game put back is written again (three times at most).
//                Setting the byte alone stops new spawns.
//                SetTrafficEnable(false) also sends a
//               despawn message 0x60 as well, which clears the road.
//   traffic off ALSO holds the setting traffic_density_scale at 0 (world_tuning.cpp: the zones' traffic density 0, and its gate holds the enable
//               byte at 0 every update whatever writes it); `traffic on` and the scene's end give both back. ORDER: that gate saves the byte it finds when it
//               closes, and puts it back when it opens, so the native is called one update AFTER the setting was taken (the gate runs at the top of
//               every update, before this code): called before, the gate would save the 0 the native wrote and "restore" it at the end. The byte the
//               game had before the scene is read when the setting is taken, so the end gives the native the right value.
//   peds <scale>, parked <scale>
//               the settings ped_density_scale / parked_car_scale held for the scene (the old value and its origin come back, as for `set`): the
//               timeline's numbers, 0 to 2. (A 0 closes that spawner for new spawns; what is on the road stays until it leaves: `peds off` also
//               calls the native.) A world key holds a setting through the same list as a `set` key and lets go of it when the key does.
//   police      PoliceManager_SetAllPoliceActive (a native: no byte to read back).
//   timescale   MCLATimeScaleOverride (the global function at the end of this file, a midasm hook in larecomp_config.toml): after
//               float read from r3+84 into f13 in the engine timer sub_821BDA90 it puts the scene's scale into f13, the register the timer
//               multiplies the frame's step by. The word at timer + 0x54 (0x827D7554) is NOT the control, it is a copy: the main
//               loop (sub_822C1FA8) overwrites it every frame with the game's global 0x827E1C34 (floor 0.1 from the image
//               0x82004288; forced back to 1.0 when sub_82387A18 is true, probably a network game [CHECK]; the time-warp
//               effects of sub_82653920 and the replay camera sub_822A76B8 write that global), so a scene's write to the word
//               was undone before the timer read it (the first run: "something else set the time scale" 100 times, engine
//               step ratio 1.000). Overriding in the timer beats all of that and goes below 0.1. A frozen transport asks the game's
//               pause manager to skip simulation; the timer keeps its finite 1e-4 s minimum step and reciprocal 10000 for consumers that still run.
//               The state line says what the engine really did: the scaled step over the unscaled one (timer + 0x08 / + 0x58);
//               "game" is the scale the game's own code gave the timer. Not applied during an external pause, in a menu or a load.
//   set         a setting through larecomp::SetCvarForScene (SetFlagByName, and the old value and its origin are kept: the value comes back
//               when the scene ends, and a save of the settings in the middle of the scene does not write the scene's value). Only live
//               (hot reload) settings, and not the ones CvarRefusal (scene.h) names: a scene cannot start a program or write a file.
//   label, mark logged. Labels are data for the compositor: nothing is drawn in the game.
//   capture     nothing here: capture_mode.cpp registers the applier that asks for a take (a fixed step, the frame gate and the readback)
//               from the `capture fps` key to `capture off` or the scene's end, with the take's name, sink and state log. The
//               take copies the scene file (SceneFilePath) and reads the game's state for its state log (SampleGameState).
//   split       the renderer's before/after split position (split_runtime.cpp: a TrackApplier that writes mcla_gpu_split).
//   camera, cut, hud, car
//               nothing here: camera_runtime.cpp, hud_runtime.cpp and cars.cpp register a TrackApplier (scene_runtime.h) each.
//   start       no applier yet (the preamble: save, seed, warp, car slot); the runner says so in the log.
//
// The scene ends at its `end` (a scene with none runs until the cvar is cleared): everything it changed goes back, the world
// tracks to the game's own, the settings to their old values, the toggles to what the bytes were.
//
// The guest addresses are declared with the other engine hooks (hooks_internal.h,
// cutscene_gallery.cpp, time_of_day.cpp, cin_fixedstep.cpp).
//

#include "scene_runtime.h"
#include "settings/immortal.h"
#include "mc_engine/menus/pause_menu.h"
#include "scene_want.h"
#include "spots.h"

#include "settings/larecomp_settings.h"
#include <rex/ppc/context.h>
#include <rex/ppc/call.h>
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/function_dispatcher.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "mc_engine/core/config_save.h"
#include "mc_engine/input/synthetic_start.h"
#include "mc_engine/gameplay/time_of_day.h"
#include "discord_rpc/discord_rpc.h"
#include "larecomp_log.h"
#include "capture_mode.h"
#include "capture_core.h"
#include "native_call.h"
#include "state_log.h"

#if defined(LARECOMP_HAS_GPU)
#include "cars.h"
#include "director/director.h"
#include "director/session_settle.h"
#include "gpu/env_hold_link.h"
#include "gpu/gfx_preset_apply.h"
#include "gpu/gpu.h"
#include "gpu/scene_noise.h"
#endif

#include "../hooks/hooks.h"  // MCLATimeScaleOverride, defined at the end of this file
#include "scene_time.h"
#include "scenery_phase.h"
#include "police_hold.h"
#include "larecomp_guest.h"

// ---------------------------------------------------------------- cvars

namespace mc::cinematic {

namespace {

// ---------------------------------------------------------------- guest addresses

constexpr uint32_t kGuestScaledDelta = 0x827D7508;    // timer + 0x08: the frame's delta after the time scale (hooks_internal.h)
constexpr uint32_t kGuestUnscaledDelta = 0x827D7558;  // timer + 0x58: the frame's delta before the time scale
constexpr uint32_t kGuestTimeScale = 0x827D7554;      // timer + 0x54: the scale the game's own code gave the timer (read only here)
constexpr uint32_t kPauseStatePtr = 0x828CCEA0;       // +4 paused, +10 run-one-frame (map_warp.cpp, cutscene_gallery.cpp)
constexpr uint32_t kAmbientMgrPtr = 0x8286D8E4;       // the ambient manager (world_tuning.cpp)
constexpr uint32_t kCareerPtr = 0x8286D8DC;
constexpr uint32_t kClearDistricts = 0x826CEFE8;       // mcSlotSystem_ClearAllDistricts
constexpr uint32_t kDistrictsClean = 0x826CEFF0;       // mcSlotSystem_AreDistrictsClean
constexpr uint32_t kEvaluateDistricts = 0x826D01A0;    // mcSlotSystem_EvaluateAllDistricts
constexpr uint32_t kPlayerMgrPtr = 0x82874374;
constexpr uint32_t kRacerEntityAt = 48;    // racer + 48: its entity (map_warp.cpp)
constexpr uint32_t kEntityMatrixAt = 28;   // entity + 28: a pointer to the live matrix, whose 16 floats start at +16
constexpr uint32_t kPlayerValidFn = 0x821E80F8;       // (playerMgr, index) -> bool
constexpr uint32_t kPlayerRacerFn = 0x822A3998;       // (playerMgr, index) -> racer
constexpr uint32_t kPlayerSweep = 4;
constexpr uint32_t kPauseRequestFn = 0x822D26D0;  // queues a request on the pause manager

WorldPauseLease g_world_pause;
bool g_world_pause_warned = false;

struct ToggleDef {
    const char* name;
    uint32_t wrapper;  // the script native's wrapper
    uint32_t byte;     // the enable byte the native stores first (cin_fixedstep.cpp); 0 = none to read
    int WorldState::*field;
};
constexpr ToggleDef kToggles[] = {
    {"traffic", 0x826D67F0, 0x8282A7C8, &WorldState::traffic},  // AmbientMgr_SetTrafficEnable
    {"peds", 0x826D6810, 0x8282A7C9, &WorldState::peds},        // AmbientMgr_SetPedsEnable
    {"parked", 0x826D6830, 0x8282A7CA, &WorldState::parked},    // AmbientMgr_SetParkedCarsEnable
    {"police", 0x82703240, 0, &WorldState::police},             // PoliceManager_SetAllPoliceActive
};
constexpr size_t kToggleCount = sizeof(kToggles) / sizeof(kToggles[0]);

uint8_t* Membase() {
    auto* rt = REX_RUNTIME();
    return rt ? rt->GetMembase().GetBase() : nullptr;
}

uint32_t R32(const uint8_t* base, uint32_t ea) {
    return (uint32_t(base[ea + 0]) << 24) | (uint32_t(base[ea + 1]) << 16) | (uint32_t(base[ea + 2]) << 8) | uint32_t(base[ea + 3]);
}

float RF(const uint8_t* base, uint32_t ea) {
    const uint32_t v = R32(base, ea);
    float f;
    std::memcpy(&f, &v, sizeof(f));
    return f;
}

PPCFunc* GuestFn(uint32_t addr) {
    auto* rt = REX_RUNTIME();
    if (!rt) return nullptr;
    return rt->FindFunction(addr).value_or(nullptr);
}

bool EnginePaused(const uint8_t* base) {
    const uint32_t p = R32(base, kPauseStatePtr);
    return p != 0 && base[p + 4] != 0 && base[p + 10] == 0;  // pause manager state used by map_warp.cpp
}

bool GamePaused(const uint8_t* base) {
    return SceneUpdateBlockedByGamePause(EnginePaused(base), g_world_pause.Owns(), PauseMenuOpen());
}

bool DispatchWorldPauseRequest(WorldPauseRequest request, const uint8_t* base) {
    if (!base || request == WorldPauseRequest::kNone || request == WorldPauseRequest::kYieldToGamePause) return false;
    const uint32_t manager = R32(base, kPauseStatePtr);
    if (!manager) return false;
    PPCFunc* fn = GuestFn(kPauseRequestFn);
    if (!fn) {
        if (request == WorldPauseRequest::kPauseSimulation && !g_world_pause_warned) {
            g_world_pause_warned = true;
            LARECOMP_APP_WARN("[scene] the pause manager request is unavailable; the timer stays finite but the world hold cannot be applied");
        }
        return false;
    }
    uint32_t code = 0;
    switch (request) {
        case WorldPauseRequest::kPauseSimulation:
        case WorldPauseRequest::kResumeSimulation:
        case WorldPauseRequest::kFrameAdvance: code = PauseManagerCode(request); break;
        case WorldPauseRequest::kYieldToGamePause:
        case WorldPauseRequest::kNone: return false;
    }
    larecomp::guest::Call<void>(fn, manager, code);
    if (request == WorldPauseRequest::kPauseSimulation) LARECOMP_APP_INFO("[scene] paused the world through the game's full simulation pause");
    else if (request == WorldPauseRequest::kResumeSimulation) LARECOMP_APP_INFO("[scene] resumed the world through the game's full simulation pause");
    return true;
}

void ReconcileWorldPause(bool enabled, bool wants_hold, bool game_paused, int pending_steps, const uint8_t* base) {
    if (!base) {
        g_world_pause.Reset();
        return;
    }
    g_world_pause.ObserveSteps(pending_steps);
    const uint32_t manager = R32(base, kPauseStatePtr);
    if (!manager) {
        if (!enabled || !wants_hold) g_world_pause.Reset();
        else if (!g_world_pause_warned) {
            g_world_pause_warned = true;
            LARECOMP_APP_WARN("[scene] the pause manager is not ready; the timer stays finite but the world hold cannot be applied yet");
        }
        return;
    }
    ReconcileWorldPauseLease(g_world_pause, enabled, wants_hold, game_paused, base[manager + 4] != 0, pending_steps,
                             [&](WorldPauseRequest request) { return DispatchWorldPauseRequest(request, base); });
}

// The player's racer (0 in a menu, the garage, a loading screen).
uint32_t PlayerRacer(const uint8_t* base) {
    const uint32_t mgr = R32(base, kPlayerMgrPtr);
    PPCFunc* valid_fn = GuestFn(kPlayerValidFn);
    PPCFunc* racer_fn = GuestFn(kPlayerRacerFn);
    if (!mgr || !valid_fn || !racer_fn) return 0;
    for (uint32_t i = 0; i < kPlayerSweep; ++i) {
        if (!(larecomp::guest::Call<uint32_t>(valid_fn, mgr, i) & 0xFF)) continue;
        if (const uint32_t r = larecomp::guest::Call<uint32_t>(racer_fn, mgr, i)) return r;
    }
    return 0;
}

// A car on the road and the ambient manager built: the world the tracks apply to.
bool WorldReady(const uint8_t* base) {
    return R32(base, kAmbientMgrPtr) != 0 && PlayerRacer(base) != 0;
}

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::filesystem::path PathFromUtf8(const std::string& s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

std::string Utf8FromPath(const std::filesystem::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

std::string Fmt(double v, const char* spec = "%.2f") {
    char buf[40];
    std::snprintf(buf, sizeof(buf), spec, v);
    return buf;
}

const char* EaseName(Ease e) {
    switch (e) {
        case Ease::kLinear: return "linear";
        case Ease::kIn: return "in";
        case Ease::kOut: return "out";
        case Ease::kInOut: return "inout";
    }
    return "?";
}

// One key as the log writes it.
std::string Describe(const Event& e) {
    std::string out = std::string(TrackName(e.track)) + " ";
    switch (e.track) {
        case Track::kHour:
            if (e.release) return out + "free (the game's own day cycle)";
            if (e.has_from) return out + Fmt(e.from) + ".." + Fmt(e.to) + " over " + Fmt(e.over) + " s, ease " + EaseName(e.ease);
            return out + Fmt(e.to) + " (held)";
        case Track::kWeather:
            if (e.release) return out + "game (the game's own weather)";
            return out + (Weather_IndexToName(e.index) ? Weather_IndexToName(e.index) : "?");
        case Track::kScenery:
            return out + (e.state ? "scene" : "game");
        case Track::kPeds:
        case Track::kParked:
            if (e.state == kStateScale) return out + Fmt(e.to) + " (the setting " + (e.track == Track::kPeds ? "ped_density_scale" : "parked_car_scale") + ", held for the scene)";
            return out + (e.state ? "on" : "off");
        case Track::kTraffic:
            return out + (e.state ? "on" : "off (the native, and the setting traffic_density_scale held at 0)");
        case Track::kPolice:
        case Track::kRacers:
            return out + (e.state ? "on" : "off");
        case Track::kTimeScale:
            out += e.has_from ? Fmt(e.from) + ".." + Fmt(e.to) : Fmt(e.to);
            if (e.over > 0.0) out += " over " + Fmt(e.over) + " s, ease " + EaseName(e.ease);
            return out;
        case Track::kCvar:
            return out + e.name + " = " + e.text;
        case Track::kLabel:
            out += "\"" + e.text + "\"";
            if (!e.side.empty()) out += " side " + e.side;
            if (e.fade > 0.0) out += " fade " + Fmt(e.fade) + " s";
            if (e.over > 0.0) out += " for " + Fmt(e.over) + " s";
            return out + " (data for the compositor: nothing is drawn in the game)";
        case Track::kMark:
            return out + e.name;
        case Track::kInput:
            return out + (e.name == "throttle" ? "throttle " : "pause ") + std::to_string(e.state) + " updates";
        case Track::kPreset:
        case Track::kPresetLabel:
            return out + e.text;
        case Track::kCapture:
            if (!e.state) return out + "off (the take ends)";
            out += "fps " + Fmt(e.to, "%.6g") + " (a take: the game steps by 1/fps and every frame is read back)";
            if (!e.name.empty()) out += " name " + e.name;
            if (!e.text.empty()) out += " sink " + e.text;
            if (e.index >= 0) out += std::string(" statelog ") + (e.index ? "on" : "off");
            return out;
        case Track::kSplit:
            if (e.release) return out + "off (the effects are applied everywhere)";
            if (e.has_from) return out + Fmt(e.from) + ".." + Fmt(e.to) + " over " + Fmt(e.over) + " s, ease " + EaseName(e.ease);
            return out + Fmt(e.to) + " (held)";
        default:
            break;
    }
    for (const std::string& w : e.words) out += w + " ";
    if (!e.words.empty()) out.pop_back();
    return out;
}

// ---------------------------------------------------------------- the runner

struct SavedCvar {
    std::string name;
    std::string before;
};

// The density settings a world key holds (WantedScale): the cvar, a name for the log.
constexpr size_t kScaleCount = 3;
constexpr const char* kScaleCvars[kScaleCount] = {"traffic_density_scale", "ped_density_scale", "parked_car_scale"};
constexpr const char* kScaleKeys[kScaleCount] = {"traffic off", "peds", "parked"};

struct ToggleState {
    int orig = -1;     // the byte before the scene touched it (police: on)
    int applied = -1;  // what the scene made it, -1 = untouched
    int retries = 0;
    int failures = 0;
};

constexpr size_t kMaxAppliers = 8;  // camera, capture, cars, hud, and room for the free-camera recorder and the audio take
const TrackApplier* g_appliers[kMaxAppliers] = {};
size_t g_applier_count = 0;

// The scale the engine timer's hook hands the engine; negative = the game's own. Set on the game thread by the runner, read by the
// hook on whichever thread calls the timer.
std::atomic<float> g_timescale_override{-1.0f};
PoliceHold g_police_hold;

#if defined(LARECOMP_HAS_GPU)
namespace gfx = mcla::gpu::gfx_preset;
std::atomic<unsigned> g_preset_cycles{0};
std::atomic<bool> g_preset_label{false};

struct PresetSession {
    std::optional<gfx::Preset> preview, take, applied;
    std::optional<bool> label;
    int preview_key = 0;
    unsigned take_mask = 0, warm = 0, warmed = 0;
    int warming = -1;
    int64_t deadline = 0;
    director::SessionSettle settle;
    bool failed = false;
    bool active = false;
};
#endif

struct Runner {
    bool armed = false;
    std::string requested;  // the value of mcla_scene this run was armed for
    std::string path;       // where it was looked for
    std::string file_name;  // for the diagnostics
    int restart_seen = 0;
    SceneState state = SceneState::kOff;

    ReloadWatcher watcher;
    int64_t next_poll_ms = 0;
    bool have_scene = false;
    Scene scene;
    EventCursor cursor;
    SceneClock clock;
    int started_ticks = 0;  // updates spent waiting for the world, for the log

    bool hour_active = false;
    bool weather_active = false;
    bool timescale_active = false;
    bool paused = false;          // this update: an external game pause is active (the scene's own pause is ignored here)
    double ts_used = -1.0;        // the scale the timer was given for the frame it just timed (the previous update's), -1 = none
    int ts_unfollowed = 0;        // updates in a row in which the engine's step ratio was not that scale
    bool ts_warned = false;
    ToggleState toggles[kToggleCount];
    // The density settings the timeline holds (traffic_density_scale, ped_density_scale, parked_car_scale): the value held (-1 = not held), whether the
    // cvar took it, and the update that took it (the traffic native waits one update after it).
    double scale_applied[kScaleCount] = {-1.0, -1.0, -1.0};
    bool scale_held[kScaleCount] = {false, false, false};
    uint64_t scale_tick[kScaleCount] = {0, 0, 0};
    uint64_t world_tick = 0;  // updates run with the world in force
    std::vector<SavedCvar> saved;
    int unapplied[32] = {};  // keys of tracks nobody applies, by Track (a bit each in TrackBit: 32 at most)
    double next_state_log = 0.0;
    bool state_pending = false;  // a state line queued by the last update, written by the next (see RunAt)
    double state_t = 0.0;
    WorldState state_w;
    int calls_this_tick = 0;
    int waiting_ticks = 0;
    larecomp::input::ScenePadHold scene_pad;

    // The Director's handles (SceneHold, SceneSeekTo, ... in scene_runtime.h). Reset with the rest when a scene is armed.
    SceneHoldState transport_hold;
    bool dir_staged_start = false;
    bool capture_warmup = false;
    bool capture_ready = false;
    SceneCaptureResets capture_resets;
    int64_t capture_wait_since = 0;
    std::string capture_error;
#if defined(LARECOMP_HAS_GPU)
    uint64_t settled_env = 0;
    uint64_t capture_env = 0;
#endif
    double dir_pin = -1.0;      // >= 0: the clock is put at this time every update (a seek; it stays until play, pause or another seek)
    bool dir_override_on = false;
    WorldState dir_override;    // the live preview of the world (world.set without commit): its set fields replace the timeline's
    bool ready_open = true;     // the ready gate let the clock go from t = 0 (true when no gate is installed)
    int64_t ready_since_ms = 0;
    bool ready_warned = false;
    uint64_t updates = 0;       // updates run with a scene loaded
    uint64_t begin_update = 0;  // the update count when the scene (re)started: the ready gate waits a few updates after it

    // The scene's named places (spots.h): the table of the spots files read for the last parse and the stamps they had, so a changed spots file reloads the scene.
    LoadedSpots spots;
#if defined(LARECOMP_HAS_GPU)
    PresetSession preset;
#endif
};
Runner& g = larecomp::Leak<Runner>();
std::string& g_hold_load = larecomp::Leak<std::string>();
std::string& g_director_load = larecomp::Leak<std::string>();
bool g_capture_load = false;

void ReconcileTransportPause() {
    uint8_t* base = Membase();
    const bool game_paused = base && GamePaused(base);
    const bool wants_pause = WantsWorldPause(g.transport_hold.held, g.transport_hold.frozen, game_paused);
    ReconcileWorldPause(larecomp::settings::mcla_scene_pause_world.Get(), wants_pause, game_paused,
                        g.transport_hold.pending_steps, base);
    if (!g.have_scene) {
        g_timescale_override.store(-1.0f, std::memory_order_relaxed);
        return;
    }
    WorldState world = EvaluateWorld(g.scene, g.clock.time());
    if (g.dir_override_on && g.dir_override.timescale_set) {
        world.timescale_set = true;
        world.timescale = g.dir_override.timescale;
    }
    const bool loading = g.transport_hold.held && !g.transport_hold.frozen;
    const bool authored = !loading && world.timescale_set;
    const double scale = authored ? TimeScaleForEngine(world.timescale) : -1.0;
    const double want = TransportTimeScaleOverride(g.transport_hold.held, g.transport_hold.frozen, ScenePresetWarming(), game_paused,
                                                   g.transport_hold.pending_steps, authored, scale);
    g_timescale_override.store(static_cast<float>(want), std::memory_order_relaxed);
}

// District scripts finish clearing asynchronously. Keep the pending restoration
// across a scene change or disarm, while the same free-roam world is still up.
struct RacerHold {
    uint32_t career = 0;
    bool changed = false;
    bool clearing = false;
    bool clean_reported = false;
    bool releasing = false;
    bool warned = false;
};
RacerHold g_racer_hold;

// What the Director installed: the observer of loads and keys, the gate that holds t = 0 until the cars and the streaming are ready, and whether a changed
// file is loaded in place. Not part of the Runner: they outlive a scene that is armed again.
const SceneObserver* g_observer = nullptr;
bool (*g_ready_gate)() = nullptr;
std::atomic<bool> g_soft_reload{false};
constexpr int64_t kReadyGateMaxMs = 30000;  // the gate opens after this long whatever it says: a car that never comes must not hold a scene for ever

#if defined(LARECOMP_HAS_GPU)

void ApplyPreset(std::optional<gfx::Preset> preset, double t) {
    auto& s = g.preset;
    const bool changed = !s.active || s.applied != preset;
    if (!gfx::SetSessionPreset(preset)) {
        if (!s.failed) LARECOMP_APP_ERROR("[scene] preset {} unavailable at t={:.6f}", preset ? gfx::Id(*preset) : "restore", t);
        s.failed = true;
        return;
    }
    if (changed && preset) LARECOMP_APP_INFO("[scene] graphics preset {} at t={:.6f}", gfx::Id(*preset), t);
    s.applied = preset;
    s.active = preset.has_value();
}

void PlanPresetWarmup() {
    auto& s = g.preset;
    unsigned wanted = s.take_mask;
    for (const Event& e : g.scene.events) {
        if (e.track == Track::kPreset) wanted |= 1u << e.state;
    }
    gfx::retain_scene_resources.store(wanted != 0, std::memory_order_relaxed);
    gfx::retain_scene_rt_resources.store((wanted & (1u << gfx::Col(gfx::Preset::kEnhancedRt))) != 0,
                                         std::memory_order_relaxed);
    s.warm = wanted & ~s.warmed;
    s.warming = -1;
    s.deadline = 0;
    s.settle = {};
    gfx::warming_scene.store(s.warm != 0, std::memory_order_release);
}

void ReleasePresets() {
    gfx::SetSessionPreset(std::nullopt);
    gfx::warming_scene.store(false, std::memory_order_release);
    gfx::retain_scene_resources.store(false, std::memory_order_relaxed);
    gfx::retain_scene_rt_resources.store(false, std::memory_order_relaxed);
    g_preset_label.store(false, std::memory_order_release);
    g.preset = {};
}

void RunPresetTrack(double t) {
    auto& s = g.preset;
    if (s.warm != 0) {
        //
        if (s.warming < 0) {
            for (int i = 0; i < gfx::kPresetCount; ++i) {
                if ((s.warm & (1u << i)) == 0) continue;
                s.warming = i;
                break;
            }
            s.deadline = NowMs() + 45000;
            s.settle = {};
            gfx::warm_frame_generation.store(0, std::memory_order_relaxed);
            ApplyPreset(static_cast<gfx::Preset>(s.warming), t);
            return;
        }
        const auto present = mcla::gpu::scene_noise::Get().presents.load(std::memory_order_relaxed);
        const bool ready = gfx::warm_frame_generation.load(std::memory_order_acquire) == gfx::Generation() + 1 &&
                           SceneCarsSettled() && director::StreamingDone();
        if (!s.settle.Observe(ready, present, 20)) {
            if (NowMs() >= s.deadline) {
                LARECOMP_APP_ERROR("[scene] preset warm-up timed out for {}", gfx::Id(static_cast<gfx::Preset>(s.warming)));
                s.failed = true;
            }
            return;
        }
        LARECOMP_APP_INFO("[scene] warmed graphics preset {}", gfx::Id(static_cast<gfx::Preset>(s.warming)));
        const unsigned bit = 1u << s.warming;
        s.warmed |= bit;
        s.warm &= ~bit;
        s.warming = -1;
        if (s.warm != 0) return;
        gfx::warming_scene.store(false, std::memory_order_release);
    }
    const PresetTrackState track = EvaluatePreset(g.scene, t);
    if (s.preview && track.line != s.preview_key) s.preview.reset();
    if (s.active || s.preview || track.preset || s.take) {
        ApplyPreset(s.take ? s.take : s.preview ? s.preview : track.preset, t);
    }
    g_preset_label.store(s.label.value_or(track.label), std::memory_order_release);
}

#endif

bool HandledByApplier(Track t) {
    for (size_t i = 0; i < g_applier_count; ++i) {
        if (g_appliers[i]->tracks & TrackBit(t)) return true;
    }
    return false;
}

// "scene.scene" -> as given when it exists, else in scenes/, with .scene added when it has no extension.
std::string ResolvePath(const std::string& want) {
    std::vector<std::string> tries{want};
    const bool has_ext = PathFromUtf8(want).has_extension();
    if (!has_ext) tries.push_back(want + ".scene");
    const bool absolute = PathFromUtf8(want).is_absolute();
    if (!absolute) {
        tries.push_back("scenes/" + want);
        if (!has_ext) tries.push_back("scenes/" + want + ".scene");
    }
    std::error_code ec;
    for (const std::string& t : tries) {
        if (std::filesystem::is_regular_file(PathFromUtf8(t), ec)) return t;
    }
    return want;
}

std::string LeafName(const std::string& path) {
    return Utf8FromPath(PathFromUtf8(path).filename());
}

// ---------------------------------------------------------------- applying

void ApplyToggle(size_t i, int want, uint8_t* base, int budget) {
    const ToggleDef& d = kToggles[i];
    ToggleState& s = g.toggles[i];
    const int byte = d.byte ? static_cast<int>(base[d.byte] != 0) : -1;
    int target = want;
    if (want < 0) {
        if (s.applied < 0) return;  // the scene never touched it
        target = s.orig >= 0 ? s.orig : 1;
    } else if (s.applied == want && (byte < 0 || byte == want)) {
        return;  // in force
    }
    if (g.calls_this_tick >= budget) return;  // one native an update while running; the next update takes the rest
    if (want >= 0 && s.applied == want) {
        // In force once and the byte went back: the game wrote it (a cutscene, a hangout).
        if (s.retries >= 3) return;
        ++s.retries;
        LARECOMP_APP_WARN("[scene] {}: the game set {} back to {} after the scene made it {}: calling the native again ({} of 3)",
                          d.name, d.name, byte, want, s.retries);
    } else if (want >= 0) {
        s.retries = 0;
    }
    if (s.failures >= 3) return;
    if (s.orig < 0) s.orig = byte >= 0 ? byte : 1;
    ++g.calls_this_tick;
    const NativeResult r = CallNative(d.wrapper, {static_cast<uint32_t>(target)});
    if (!r.called) {
        ++s.failures;
        LARECOMP_APP_WARN("[scene] {} {}: the native at 0x{:08X} could not be called ({}){}", d.name, target ? "on" : "off", d.wrapper,
                          "not on a guest thread, no such function, or no block for the context",
                          s.failures >= 3 ? "; giving up on it" : "");
        return;
    }
    const int after = d.byte ? static_cast<int>(base[d.byte] != 0) : -1;
    LARECOMP_APP_INFO("[scene] {} {}{}: native 0x{:08X} called in {:.2f} ms; enable byte {} -> {}{}", d.name, target ? "on" : "off",
                      want < 0 ? " (given back)" : "", d.wrapper, r.ms, byte, after,
                      (d.byte && after != target) ? "  <-- the byte is not what was asked" : "");
    if (want < 0) {
        s.applied = -1;
        s.orig = -1;
        s.retries = 0;
    } else {
        s.applied = want;
    }
}

// The time scale track. The scale itself is put into the engine timer by MCLATimeScaleOverride (the end of this file); here it is
// decided what that hook hands over, and checked that the engine took it.
void ApplyTimeScale(const WorldState& w, const uint8_t* base) {
    // What the engine made of the scale it was given for the frame it just timed (the previous update's value, set below).
    if (g.ts_used >= 0.0) {
        const double ratio = EngineStepRatio(RF(base, kGuestScaledDelta), RF(base, kGuestUnscaledDelta));
        if (TimeScaleFollowed(g.ts_used, ratio)) {
            g.ts_unfollowed = 0;
        } else if (++g.ts_unfollowed >= 120 && !g.ts_warned) {
            g.ts_warned = true;
            LARECOMP_APP_WARN("[scene] timescale: the engine's step ratio is {:.3f} and the scene asks for {:.3f}, {} updates in a row: "
                              "the timer hook (MCLATimeScaleOverride) may not be in this build, or the engine's 1e-4 s minimum step "
                              "limits this scale at the current frame rate",
                              ratio, g.ts_used, g.ts_unfollowed);
        }
    }
    // A staged take holds only the timeline. A frozen hold keeps the timer finite and asks the game's pause manager to stop simulation.
    const bool loading_take = g.transport_hold.held && !g.transport_hold.frozen;
    const bool warming = ScenePresetWarming();
    ReconcileTransportPause();
    const bool authored = !loading_take && w.timescale_set;
    const double scale = authored ? TimeScaleForEngine(w.timescale) : -1.0;
    const double want = TransportTimeScaleOverride(g.transport_hold.held, g.transport_hold.frozen, warming, g.paused,
                                                   g.transport_hold.pending_steps, authored, scale);
    g_timescale_override.store(static_cast<float>(want), std::memory_order_relaxed);
    g.ts_used = want;
    if (authored || g.transport_hold.frozen) {
        if (!g.timescale_active) {
            g.timescale_active = true;
            LARECOMP_APP_INFO("[scene] timescale: the scene's scale goes into the engine timer from now on (the game's own is {:.3f}); "
                              "the word at 0x827D7554 is only a copy the main loop rewrites every frame", RF(base, kGuestTimeScale));
        }
    } else if (g.timescale_active) {
        g.timescale_active = false;
        g.ts_unfollowed = 0;
        LARECOMP_APP_INFO("[scene] timescale: back to the game's own");
    }
}

// Not running now (a menu, a load): the engine runs at its own scale until the next update that runs the scene.
void StandDownTimeScale(bool keep_world_pause) {
    g_timescale_override.store(-1.0f, std::memory_order_relaxed);
    uint8_t* base = Membase();
    const uint32_t manager = base ? R32(base, kPauseStatePtr) : 0;
    if (!base || !manager) {
        g_world_pause.Reset();
    } else {
        ReleaseScenePauseForStandDown(g_world_pause, base[manager + 4] != 0, GamePaused(base),
                                      [&](WorldPauseRequest request) { return DispatchWorldPauseRequest(request, base); },
                                      keep_world_pause);
    }
    g.ts_used = -1.0;
    g.ts_unfollowed = 0;
}

// What the timeline wants a density setting at: -1 = not held. `traffic off` holds traffic_density_scale at 0 (the world's traffic key has no scale of its own).
double WantedScale(size_t i, const WorldState& w) {
    switch (i) {
        case 0: return w.traffic == 0 ? 0.0 : -1.0;
        case 1: return w.peds_scale;
        default: return w.parked_scale;
    }
}

// A setting held for a world key, through the same hold as a `set` key's (SetCvarForScene: the old value and where it came from are kept; a save in the middle
// of the scene does not write the scene's value). False when this build has no such setting, or it does not take the value.
bool HoldCvar(const char* name, const std::string& value, const char* why) {
    const larecomp::cvar::FlagEntry* info = larecomp::cvar::GetFlagInfo(name);
    if (!info) {
        LARECOMP_APP_WARN("[scene] {}: no setting called '{}' in this build: only the switch applies", why, name);
        return false;
    }
    if (info->type == larecomp::cvar::FlagType::Command || info->lifecycle != larecomp::cvar::Lifecycle::kHotReload) {
        LARECOMP_APP_WARN("[scene] {}: '{}' is not a live setting", why, name);
        return false;
    }
    const std::string before = larecomp::cvar::GetFlagByName(name);
    const bool known = std::any_of(g.saved.begin(), g.saved.end(), [&](const SavedCvar& s) { return s.name == name; });
    if (!larecomp::SetCvarForScene(name, value)) {
        LARECOMP_APP_WARN("[scene] {}: '{}' did not take '{}' (a value out of its range, or not of its kind)", why, name, value);
        return false;
    }
    if (!known) g.saved.push_back({name, before});
    LARECOMP_APP_INFO("[scene] {}: {} = {} (was {})", why, name, larecomp::cvar::GetFlagByName(name), before);
    return true;
}

void ReleaseCvar(const char* name, const char* why) {
    const auto it = std::find_if(g.saved.begin(), g.saved.end(), [&](const SavedCvar& s) { return s.name == name; });
    if (it == g.saved.end()) return;
    if (larecomp::RestoreCvarForScene(name)) LARECOMP_APP_INFO("[scene] {}: {} back to {}", why, name, it->before);
    else LARECOMP_APP_WARN("[scene] {}: {} could not be put back to {}", why, name, it->before);
    g.saved.erase(it);
}

// The density settings the world keys hold: taken when a key asks, given back when it lets go (and by RestoreCvars at the end).
void ApplyScales(const WorldState& w, const uint8_t* base) {
    for (size_t i = 0; i < kScaleCount; ++i) {
        const double want = WantedScale(i, w);
        if (want == g.scale_applied[i]) continue;
        if (want >= 0.0) {
            if (i == 0 && g.toggles[0].orig < 0 && base) {
                g.toggles[0].orig = static_cast<int>(base[kToggles[0].byte] != 0);  // the game's own byte, before the setting's gate can close and zero it
            }
            g.scale_held[i] = HoldCvar(kScaleCvars[i], Fmt(want, "%.6g"), kScaleKeys[i]);
            g.scale_applied[i] = want;
            g.scale_tick[i] = g.world_tick;
        } else {
            if (g.scale_held[i]) ReleaseCvar(kScaleCvars[i], kScaleKeys[i]);
            g.scale_held[i] = false;
            g.scale_applied[i] = -1.0;
        }
    }
}

void ApplyRacers(int want, const uint8_t* base) {
    auto& hold = g_racer_hold;
    if (want != 0 && !hold.career) return;
    const uint32_t career = base && RpcInFreeRoam() ? R32(base, kCareerPtr) : 0;
    if (hold.career != career) hold = {};
    if (!career) return;
    if (want != 0 && !hold.changed) {
        hold = {};
        return;
    }
    hold.career = career;
    hold.releasing = want != 0;
    const NativeResult clean = CallNative(kDistrictsClean, {}, false);
    if (!clean.called || !clean.ret_written) {
        if (!hold.warned) LARECOMP_APP_WARN("[scene] racers: could not read whether free-roam district slots are clear");
        hold.warned = true;
        return;
    }
    if (hold.releasing) {
        if (clean.ret && CallNative(kEvaluateDistricts, {}).called) {
            LARECOMP_APP_INFO("[scene] racers on (given back): reevaluated the free-roam district slots");
            hold = {};
        }
    } else if (clean.ret) {
        if (!hold.clean_reported) LARECOMP_APP_INFO("[scene] racers off: free-roam district slots are clear");
        hold.clean_reported = true;
        hold.clearing = false;
    } else if (!hold.clearing && CallNative(kClearDistricts, {}).called) {
        LARECOMP_APP_INFO("[scene] racers off: asked the game to clear its free-roam district slots");
        hold.changed = true;
        hold.clearing = true;
        hold.clean_reported = false;
    }
}

// The world tracks as they should be now. `w` all unset hands everything back. budget: natives to call this update.
void ApplyWorld(const WorldState& w, uint8_t* base, int budget) {
    g_police_hold.Set(w.police);
    if (w.hour_set) {
        TimeOfDay_SceneHour(static_cast<float>(w.hour));
        g.hour_active = true;
    } else if (g.hour_active) {
        TimeOfDay_SceneHour(-1.0f);
        g.hour_active = false;
        LARECOMP_APP_INFO("[scene] hour: the game's own day cycle again");
    }
    if (w.weather >= 0) {
        Weather_SceneIndex(w.weather);
        g.weather_active = true;
    } else if (g.weather_active) {
        Weather_SceneIndex(-1);
        g.weather_active = false;
        LARECOMP_APP_INFO("[scene] weather: the game's own again");
    }
    ApplyTimeScale(w, base);
    ApplyScales(w, base);
    ApplyRacers(w.racers, base);
    for (size_t i = 0; i < kToggleCount; ++i) {
        const int want = w.*(kToggles[i].field);
        // traffic off: the setting was taken in this update or an earlier one; the native comes one update after it, when the setting's gate has closed and saved the
        // game's own byte (see the header). Not held (a build without the setting): no wait.
        if (i == 0 && want == 0 && g.scale_held[0] && g.world_tick <= g.scale_tick[0]) continue;
        ApplyToggle(i, want, base, budget);
    }
    if (w.police == 0 && g.world_tick % 60 == 0) LogScenePolice();
}

void ApplyCvar(const Event& e) {
    // The parser already refuses these (the scene does not load); this stays because nothing else stands between a scene and the
    // program that ffmpeg's settings would start.
    if (const std::string why = CvarRefusal(e.name); !why.empty()) {
        LARECOMP_APP_ERROR("[scene] line {}: {}", e.line, why);
        return;
    }
    const larecomp::cvar::FlagEntry* info = larecomp::cvar::GetFlagInfo(e.name);
    if (!info) {
        LARECOMP_APP_WARN("[scene] line {}: no setting called '{}'", e.line, e.name);
        return;
    }
    if (info->type == larecomp::cvar::FlagType::Command) {
        LARECOMP_APP_WARN("[scene] line {}: '{}' is a command, not a setting", e.line, e.name);
        return;
    }
    if (info->lifecycle != larecomp::cvar::Lifecycle::kHotReload) {
        LARECOMP_APP_WARN("[scene] line {}: '{}' is read only at start; a scene cannot change it", e.line, e.name);
        return;
    }
    const std::string before = larecomp::cvar::GetFlagByName(e.name);
    const bool known = std::any_of(g.saved.begin(), g.saved.end(), [&](const SavedCvar& s) { return s.name == e.name; });
    if (!larecomp::SetCvarForScene(e.name, e.text)) {
        LARECOMP_APP_WARN("[scene] line {}: '{}' did not take '{}' (a value out of its range, or not of its kind)", e.line, e.name, e.text);
        return;
    }
    if (!known) g.saved.push_back({e.name, before});
    LARECOMP_APP_INFO("[scene] set {} = {} (was {})", e.name, larecomp::cvar::GetFlagByName(e.name), before);
}

// Every setting the scene took goes back to its value and its origin (default, file, command line, run time): a command-line value
// is not a change a later save would write.
void RestoreCvars() {
    for (auto it = g.saved.rbegin(); it != g.saved.rend(); ++it) {
        if (larecomp::RestoreCvarForScene(it->name)) {
            LARECOMP_APP_INFO("[scene] set {} back to {}", it->name, it->before);
        } else {
            LARECOMP_APP_WARN("[scene] {} could not be put back to {}", it->name, it->before);
        }
    }
    g.saved.clear();
    for (size_t i = 0; i < kScaleCount; ++i) {  // every setting a world key held went back with the list
        g.scale_applied[i] = -1.0;
        g.scale_held[i] = false;
    }
}

void EndAppliers() {
    for (size_t i = 0; i < g_applier_count; ++i) {
        if (g_appliers[i]->end) g_appliers[i]->end();
    }
}

void LogUnapplied() {
    std::string parts;
    for (int t = 0; t < 32; ++t) {
        if (g.unapplied[t] == 0) continue;
        if (!parts.empty()) parts += ", ";
        parts += std::string(TrackName(static_cast<Track>(t))) + " " + std::to_string(g.unapplied[t]);
    }
    if (!parts.empty()) LARECOMP_APP_INFO("[scene] keys nobody applies yet (no applier registered for them): {}", parts);
    std::memset(g.unapplied, 0, sizeof(g.unapplied));
}

void FlushState(const uint8_t* base);  // below, with the state line

void EndCaptureWarmup() {
    g.capture_resets = {};
    SetScenePreviewStep(0.0);
#if defined(LARECOMP_HAS_GPU)
    mcla::gpu::env_hold::g_scene_refresh.Abandon(g.capture_env ? g.capture_env : g.settled_env);
#endif
}

// Everything the scene changed goes back: the world, the settings, the other packages' tracks.
void ReleaseAll(const char* why) {
    TransitionSceneHold(g.transport_hold, SceneHoldTransition::kClear, false, false, 0, [] { StandDownTimeScale(false); });
    g.scene_pad.Cancel(larecomp::input::Synthetic());
    g_police_hold.Set(-1);
    CaptureSceneInterrupted();
    CaptureRequireCameraRig(-1);
    EndCaptureWarmup();
#if defined(LARECOMP_HAS_GPU)
    ReleasePresets();
#endif
    uint8_t* base = Membase();
    if (base) FlushState(base);  // the last update's state line, before the hand-back line
    LARECOMP_APP_INFO("[scene] handing the game back ({})", why);
    statelog::SceneEnd();
    scenery::SetUpdateTime(scenery::kGameTime);
    if (base) {
        g.calls_this_tick = 0;
        ApplyWorld(WorldState{}, base, 8);
    }
    StandDownTimeScale(false);
    RestoreCvars();
    EndAppliers();
    LogUnapplied();
}

// The cvars and the other packages' tracks of the scene that is going; the world stays as it is until the next one says.
void ReleaseEvents(bool keep_world_pause) {
    StandDownTimeScale(keep_world_pause);
    g.scene_pad.Cancel(larecomp::input::Synthetic());
    g_police_hold.Set(-1);
    CaptureSceneInterrupted();
    EndCaptureWarmup();
    statelog::SceneEnd();
    RestoreCvars();
    EndAppliers();
    LogUnapplied();
}

bool AuthoredCaptureWarmup() {
    return g.capture_warmup && !g.capture_ready && g.scene.capture_fps > 0.0;
}

void ApplyScenePreviewStep() {
    // The car must settle with the same timing that the scene declares for a take.
    const double step = AuthoredCaptureWarmup() ? g.scene.step : 0.0;
    SetScenePreviewStep(step);
    if (step > 0.0) LARECOMP_APP_INFO("[scene] Director capture warm-up step {:.6f} ms", step * 1000.0);
}

void BeginScene(const char* why) {
    if (g_observer && g_observer->started) g_observer->started(g.path);
    g.dir_staged_start = false;
    g.capture_ready = false;
    g.capture_resets = {};
    ApplyScenePreviewStep();
    g.capture_wait_since = 0;
    g.capture_error.clear();
    g.cursor.Reset();
#if defined(LARECOMP_HAS_GPU)
    PlanPresetWarmup();
    g.settled_env = 0;
    g.capture_env = 0;
#endif
    g.next_state_log = 0.0;
    g.state_pending = false;
    g.ready_open = (g_ready_gate == nullptr);
    g.ready_since_ms = NowMs();
    g.ready_warned = false;
    g.begin_update = g.updates;
    std::memset(g.unapplied, 0, sizeof(g.unapplied));
    LARECOMP_APP_INFO("[scene] start ({}): '{}', {}", why, g.scene.name, Summarize(g.scene));
    statelog::SceneBegin(g.scene);  // opens the state log when the scene asks for one (`statelog on`)
    for (size_t i = 0; i < g_applier_count; ++i) {
        if (g_appliers[i]->begin) g_appliers[i]->begin(g.scene);
    }
}

void LogState(double t, const uint8_t* base, const WorldState& w) {
    const float hour = TimeOfDay_GetHour();
    // What the engine really did with the time scale: the frame's scaled step over its unscaled one. "game" is the scale the game's own
    // code gave the timer (the scene's replaces it inside the timer, so the two differ while a scene's time scale runs).
    const double ratio = EngineStepRatio(RF(base, kGuestScaledDelta), RF(base, kGuestUnscaledDelta));
    const auto scale = [](double s) { return s >= 0.0 ? " x" + Fmt(s) : std::string(); };  // " x0.30" while a density setting is held
    LARECOMP_APP_INFO("[scene] t={:.2f} state: hour {} (game {:.2f}), weather {} (game {}), timescale {} (game {:.3f}, engine step ratio {:.3f}), "
                      "traffic {} peds {}{} parked {}{} police {} racers {}",
                      t, w.hour_set ? Fmt(w.hour) : std::string("-"), hour, w.weather >= 0 ? w.weather : -1, Weather_GetIndex(),
                      w.timescale_set ? Fmt(w.timescale, "%.3f") : std::string("-"), RF(base, kGuestTimeScale), ratio, w.traffic, w.peds,
                      scale(w.peds_scale), w.parked, scale(w.parked_scale), w.police, w.racers);
}

// Writes the state line the last update queued, if there is one.
void FlushState(const uint8_t* base) {
    if (!g.state_pending) return;
    g.state_pending = false;
    LogState(g.state_t, base, g.state_w);
}

// One update of a running scene (the world is there): the keys that came due, the world tracks, the other packages' tracks.
void RunAt(double t, uint8_t* base) {
    ++g.world_tick;
    g.scene_pad.Tick(larecomp::input::Synthetic());
#if defined(LARECOMP_HAS_GPU)
    RunPresetTrack(t);
#endif
    std::vector<const Event*> due;
    g.cursor.Take(g.scene, t, &due);
    for (const Event* e : due) {
        LARECOMP_APP_INFO("[scene] t={:.2f} (line {}) {}", t, e->line, Describe(*e));
        if (g_observer && g_observer->key) g_observer->key(*e, t);
        switch (e->track) {
            case Track::kCvar:
                ApplyCvar(*e);
                break;
            case Track::kHour:
            case Track::kWeather:
            case Track::kScenery:
            case Track::kTraffic:
            case Track::kPeds:
            case Track::kParked:
            case Track::kPolice:
            case Track::kRacers:
            case Track::kTimeScale:
            case Track::kLabel:
            case Track::kPreset:
            case Track::kPresetLabel:
                break;  // the world is read from the timeline below; labels are only logged
            case Track::kMark:
                statelog::NoteMark(e->name);  // the state log's next row carries it (a no-op when no log is open)
                break;
            case Track::kInput:
                if (e->name == "throttle") {
                    if (!g.scene_pad.Begin(larecomp::input::Synthetic(), static_cast<unsigned>(e->state), {.rt = 255}))
                        LARECOMP_APP_WARN("[scene] throttle input was not accepted");
                } else {
                    CaptureStartScenePause(static_cast<unsigned>(e->state));
                }
                break;
            default:
                if (!HandledByApplier(e->track)) ++g.unapplied[static_cast<int>(e->track)];
                break;
        }
    }
    g.calls_this_tick = 0;
    WorldState w = EvaluateWorld(g.scene, t);
    if (g.dir_override_on) {  // the Director's live preview: what it set replaces the timeline's value
        const WorldState& o = g.dir_override;
        if (o.hour_set) w.hour_set = true, w.hour = o.hour;
        if (o.weather >= 0) w.weather = o.weather;
        if (o.traffic >= 0) w.traffic = o.traffic;
        if (o.peds >= 0) w.peds = o.peds, w.peds_scale = -1.0;
        if (o.parked >= 0) w.parked = o.parked, w.parked_scale = -1.0;
        if (o.peds_scale >= 0.0) w.peds_scale = o.peds_scale, w.peds = -1;
        if (o.parked_scale >= 0.0) w.parked_scale = o.parked_scale, w.parked = -1;
        if (o.police >= 0) w.police = o.police;
        if (o.timescale_set) w.timescale_set = true, w.timescale = o.timescale;
    }
    ApplyWorld(w, base, 2);
    scenery::SetUpdateTime(w.scene_scenery ? t : scenery::kGameTime);
    for (size_t i = 0; i < g_applier_count; ++i) {
        if (g_appliers[i]->apply) g_appliers[i]->apply(g.scene, t);
    }
    // The state line goes out one update late. What the scene sets now (the hour, the sky, the time scale) reaches the game on its next
    // lighting update and its next timer read, so a line written in this update would show the game one step behind at every key
    // ("weather 1 (game 0)" at the very update the weather key came due).
    FlushState(base);
    if (t >= g.next_state_log) {
        g.state_pending = true;
        g.state_t = t;
        g.state_w = w;
        g.next_state_log = std::floor(t / 2.0) * 2.0 + 2.0;
    }
}

// ---------------------------------------------------------------- the file

void NoteLoaded(const std::string& text, bool ok, int errors, bool soft, const char* by) {
    if (g_observer && g_observer->loaded) g_observer->loaded(g.path, text, ok, errors, soft, by);
}

// A changed scene replaces the one that runs IN PLACE: the clock stays where it is, the settings the old scene held go
// back and those of the new scene that are due by now are taken, the keys that were due keep their effect and are not played again, and the track appliers
// that can reload (the cars: only a car whose statement changed is made again) keep what they have. An applier with no `reload` is ended and begun again with
// the new scene, which is what a restart did for it before (the camera's rig starts over: one cut).
void SoftReload(Scene&& next, const char* by) {
    const double t = g.clock.time();
    RestoreCvars();
    g.scene = std::move(next);
    g.capture_resets = {};
    ApplyScenePreviewStep();
    g.have_scene = true;
#if defined(LARECOMP_HAS_GPU)
    PlanPresetWarmup();
#endif
    for (const Event& e : g.scene.events) {
        if (e.track == Track::kCvar && e.t <= t + 1e-9) ApplyCvar(e);
    }
    g.cursor.Reset();
    std::vector<const Event*> past;
    g.cursor.Take(g.scene, t, &past);  // the keys up to now are in force already: not due again
    std::memset(g.unapplied, 0, sizeof(g.unapplied));
    for (size_t i = 0; i < g_applier_count; ++i) {
        const TrackApplier* a = g_appliers[i];
        if (a->reload) {
            a->reload(g.scene, t);
        } else {
            if (a->end) a->end();
            if (a->begin) a->begin(g.scene);
        }
    }
    LARECOMP_APP_INFO("[scene] reloaded in place by {} at t={:.2f}: '{}', {} (the clock and the cars are kept)", by, t, g.scene.name, Summarize(g.scene));
}

// The parsed scene becomes the scene (a file that was read, or the Director's own text). True when it was loaded in place.
bool ApplyScene(ParseResult&& r, const char* by) {
    const bool was_running = g.have_scene && (g.clock.state() == SceneClock::State::kRunning || g.clock.state() == SceneClock::State::kFinished);
    const bool soft = g_soft_reload.load(std::memory_order_relaxed) && g.have_scene && g.clock.state() == SceneClock::State::kRunning && !CaptureTakeActive();
    LARECOMP_APP_INFO("[scene] loaded {}: '{}', {}; {} warning(s)", g.file_name, r.scene.name, Summarize(r.scene), r.WarningCount());
    if (soft) {
        SoftReload(std::move(r.scene), by);
        return true;
    }
    if (g.have_scene) ReleaseEvents(false);
#if defined(LARECOMP_HAS_GPU)
    if (g.have_scene) ReleasePresets();
#endif
    g.scene = std::move(r.scene);
    g.have_scene = true;
    if (was_running) {
        g.clock.Restart();
        g.state = SceneState::kRunning;
        BeginScene("reloaded");
    } else {
        g.clock.Arm();
        g.state = SceneState::kWaiting;
        g.waiting_ticks = 0;
    }
    return false;
}

// The scene text parsed with the spots tables that apply to the scene's file (spots.h INTEGRATION): `spot:<name>` words become numbers, and the scene knows
// where it lies (a camera rig's route is looked for beside it). What was read stays in g.spots for the change check in PollFile.
ParseResult ParseSceneText(const std::string& text) {
    ParseResult r = ParseSceneWithSpots(text, g.path, &g.spots);
    for (const std::string& problem : g.spots.problems) LARECOMP_APP_WARN("[scene] spots: {}", problem);
    return r;
}

void LogDiagnostics(const ParseResult& r) {
    for (const Diagnostic& d : r.diagnostics) {
        const std::string line = FormatDiagnostic(d, g.file_name);
        if (d.severity == Severity::kError) LARECOMP_APP_ERROR("[scene] {}", line);
        else LARECOMP_APP_WARN("[scene] {}", line);
    }
}

void Load(const FileStamp& stamp) {
    std::ifstream in(PathFromUtf8(g.path), std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    g.watcher.Loaded(stamp);
    ParseResult r = ParseSceneText(text);
    LogDiagnostics(r);
    if (!r.Ok()) {
        LARECOMP_APP_ERROR("[scene] {}: {} error(s), {}", g.file_name, r.ErrorCount(),
                           g.have_scene ? "the scene that was loaded stays" : "nothing to run");
        if (!g.have_scene) g.state = SceneState::kFailed;
        NoteLoaded(text, false, r.ErrorCount(), false, "file");
        return;
    }
    const bool soft = ApplyScene(std::move(r), "file");
    NoteLoaded(text, true, 0, soft, "file");
}

void PollFile() {
    const int64_t now = NowMs();
    if (now < g.next_poll_ms) return;
    g.next_poll_ms = now + 250;
    const std::filesystem::path p = PathFromUtf8(g.path);
    std::error_code ec;
    FileStamp stamp;
    stamp.exists = std::filesystem::is_regular_file(p, ec);
    if (stamp.exists) {
        stamp.size = static_cast<uint64_t>(std::filesystem::file_size(p, ec));
        stamp.mtime = static_cast<int64_t>(std::filesystem::last_write_time(p, ec).time_since_epoch().count());
    }
    switch (g.watcher.Poll(stamp, now)) {
        case ReloadWatcher::Action::kNone:
            // A spots file of the scene changed (a spot moved, one was added): the scene is read again, so the shot moves at once (soft: the clock and the cars stay).
            if (g.have_scene && stamp.exists && SpotsChanged(g.path, g.spots)) {
                LARECOMP_APP_INFO("[scene] a spots file of {} changed: reading the scene again", g.file_name);
                Load(stamp);
            }
            return;
        case ReloadWatcher::Action::kMissing:
            LARECOMP_APP_WARN("[scene] {}: no such file", g.path);
            if (!g.have_scene) g.state = SceneState::kFailed;
            return;
        case ReloadWatcher::Action::kLoad:
            Load(stamp);
            return;
    }
}

void Arm(const std::string& want) {
    if (g.armed) ReleaseAll("another scene was armed");
#if defined(LARECOMP_HAS_GPU)
    else ReleasePresets();
#endif
    g = Runner{};
    g.armed = true;
    g.requested = want;
    g.path = ResolvePath(want);
    g.file_name = LeafName(g.path);
    g.restart_seen = larecomp::settings::mcla_scene_restart.Get();
    g.state = SceneState::kPending;
    LARECOMP_APP_INFO("[scene] armed: {}", g.path);
}

void Disarm(const char* why) {
    ReleaseAll(why);
    g = Runner{};
    LARECOMP_APP_INFO("[scene] off ({})", why);
}

void Restart(const char* why, bool world_ready, bool keep_world_pause) {
    ReleaseEvents(keep_world_pause);
    if (world_ready && SceneCanStart(g_observer, g.path)) {
        g.clock.Restart();
        g.state = SceneState::kRunning;
        BeginScene(why);
    } else {
        g.clock.Arm();
        g.state = SceneState::kWaiting;
        g.waiting_ticks = 0;
    }
}

// One update of a loaded scene.
void Step(uint8_t* base, bool staged_load) {
    if (g.state == SceneState::kFinished &&
        g.restart_seen == larecomp::settings::mcla_scene_restart.Get()) return;
    const bool ready = WorldReady(base);
    const bool paused = GamePaused(base);
    const float dt = RF(base, kGuestUnscaledDelta);
    const double duration = g.scene.Duration();

    if (g.restart_seen != larecomp::settings::mcla_scene_restart.Get()) {
        g.restart_seen = larecomp::settings::mcla_scene_restart.Get();
        g.dir_staged_start = staged_load;
        Restart("restart requested", ready, false);
    }

    ++g.updates;
    // The Director's hold: the clock does not move for a pause or a seek (except in the updates of a step). Before t = 0 the clock also waits until the scene's
    // cars are made and the streaming is done (the ready gate: a camera attached to a car that is still being made would hold the origin).
    const bool hold_clock = g.transport_hold.held && g.transport_hold.pending_steps == 0;
    const bool warming = g.clock.state() == SceneClock::State::kRunning && ScenePresetWarming();
    const bool was_ready = g.ready_open;
    bool gate_wait = false;
    if (!g.ready_open && g.clock.state() == SceneClock::State::kRunning && g.clock.time() <= 0.0 && g.dir_pin < 0.0) {
        bool settled = g.updates - g.begin_update >= 4 && g_ready_gate && g_ready_gate();
        const bool overdue = NowMs() - g.ready_since_ms > kReadyGateMaxMs;
        bool waiting_for_map = false;
#if defined(LARECOMP_HAS_GPU)
        if (settled && !warming && AuthoredCaptureWarmup() && mcla::gpu::Enabled()) {
            auto& refresh = mcla::gpu::env_hold::g_scene_refresh;
            if (!g.settled_env) g.settled_env = refresh.Request();
            settled = !refresh.Pending(g.settled_env);
            if (settled) LARECOMP_APP_INFO("[scene] refreshed the environment map after car and streaming readiness");
            waiting_for_map = !settled;
            if (waiting_for_map && overdue) refresh.Abandon(g.settled_env);
        }
#endif
        if (settled || overdue) {
            g.ready_open = true;
            if (overdue && !settled && !g.ready_warned) {
                g.ready_warned = true;
                std::string why = waiting_for_map ? "the environment map had no resolved products" : "world streaming was not ready";
                if (!waiting_for_map) SceneCarsSettled(&why);
                LARECOMP_APP_WARN("[scene] opening the ready gate after {} s: {}", kReadyGateMaxMs / 1000, why);
            }
        } else {
            gate_wait = true;
        }
    }
    SceneClock::Step st;
    const double take_t = CaptureStepPinnedScene(paused, !ready || hold_clock || gate_wait);
    if (take_t >= 0.0) {
        // The gate ends the take before it would step past the scene. Keep the last sampled update live through its hand-over.
        // The scene clock is exact. Game time can differ because the world runs while a take is waiting to start.
        g.clock.SetTime(take_t, -1.0);
    } else {
        double scene_dt = (std::isfinite(dt) && dt > 0.0f) ? static_cast<double>(dt) : 0.0;
        // Give the capture applier the authored key before the gate starts the next update. In particular, a long
        // preview update cannot run keys after the take begins and then rewind the clock underneath them.
        if (g.scene.capture_fps > 0.0) {
            scene_dt = capture::StepToTakeKey(g.clock.time(), scene_dt, g.scene.capture_from, !was_ready && g.ready_open);
        }
        const bool clock_paused = paused || gate_wait || warming || g.capture_wait_since != 0 ||
                                  (hold_clock && SceneHoldPausesClock(g.clock.state(), g.dir_staged_start));
        st = AdvanceSceneClock(g.clock, g_observer, g.path, ready, clock_paused, scene_dt, duration);
        double still = larecomp::settings::mcla_scene_t.Get();
        if (still < 0.0) still = g.dir_pin;
        if (still >= 0.0 && g.clock.state() == SceneClock::State::kRunning) g.clock.SetTime(still, duration);
    }

    switch (g.clock.state()) {
        case SceneClock::State::kWaiting:
            g.state = SceneState::kWaiting;
            ++g.waiting_ticks;
            return;
        case SceneClock::State::kRunning:
        case SceneClock::State::kFinished:
            break;
        case SceneClock::State::kIdle:
            return;
    }
    if (st.started) BeginScene("a car on the road and the ambient manager up");
    if (g.state == SceneState::kFinished && !st.finished) return;  // already handed back
    g.state = SceneState::kRunning;
    g.paused = paused;
    if (ready) RunAt(g.clock.time(), base);
    else StandDownTimeScale(false);
    if (!g.capture_error.empty()) {
        LARECOMP_APP_ERROR("[scene] capture could not start: {}", g.capture_error);
        ReleaseAll("the capture could not start");
        g.state = SceneState::kFailed;
        g.clock.Disarm();
        return;
    }
    if (g.transport_hold.pending_steps > 0 && ready && !warming) {
        TransitionSceneHold(g.transport_hold, SceneHoldTransition::kStepFinished, false, false, 0,
                            [] { ReconcileTransportPause(); });
    }
#if defined(LARECOMP_HAS_GPU)
    if (g.preset.failed) {
        ReleaseAll("preset unavailable");
        g.state = SceneState::kFailed;
        g.clock.Disarm();
        return;
    }
#endif
    if (st.finished) {
        LARECOMP_APP_INFO("[scene] finished at t={:.2f}", g.clock.time());
        ReleaseAll("the scene's end");
        g.state = SceneState::kFinished;
    }
}

// ---------------------------------------------------------------- mcla_scene, read from two threads
//
// What scene is asked for is kept by SceneWant (scene_want.h: no lock and no allocation on a quiet tick, and why the change callback is
// hooked up on the first ask and not from a static initializer here: on 0.11 the setting does not exist yet at static initialization).
SceneWant& g_want = larecomp::Leak<SceneWant>(SceneWant::Source{
    [](SceneWant::Notify notify) {
        return larecomp::cvar::RegisterChangeCallback(
            "mcla_scene", [notify = std::move(notify)](std::string_view, std::string_view value) { notify(value); });
    },
    [] { return larecomp::cvar::GetFlagByName("mcla_scene"); }});  // the cvar system's own locked read; none of our locks is held

}  // namespace

// ---------------------------------------------------------------- the public side

bool SceneWorldPauseOwned() {
    return g_world_pause.Owns();
}

void SceneRequestFile(const std::string& path, bool hold_at_start, bool capture_warmup) {
    g_director_load = path;
    g_capture_load = !hold_at_start && (capture_warmup || !larecomp::settings::mcla_capture_out.Get().empty());
    g_hold_load = hold_at_start ? path : std::string();
    if (larecomp::cvar::GetFlagByName("mcla_scene") == path && CurrentSceneState() != SceneState::kOff) {
        larecomp::cvar::SetFlagByName("mcla_scene_restart", std::to_string(larecomp::settings::mcla_scene_restart.Get() + 1));
    } else {
        larecomp::cvar::SetFlagByName("mcla_scene", path);
    }
}

bool PrepareDirectorSceneCapture(std::optional<bool> streamed) {
#if defined(LARECOMP_HAS_GPU)
    if (!AuthoredCaptureWarmup() || CaptureTakeActive()) return true;
    if (!g.capture_wait_since) {
        g.capture_wait_since = NowMs();
        return false;  // let the current update's car keys run before checking readiness
    }
    namespace env = mcla::gpu::env_hold;
    auto& refresh = env::g_scene_refresh;
    std::string why;
    if (!SceneCarsReadyForTake(&why)) {
        if (why.empty()) why = "the scene cars were not ready";
    } else if (!(streamed ? *streamed : g_ready_gate && g_ready_gate())) {
        why = "world streaming was not ready";
    } else {
        if (!g.capture_env) {
            g.capture_resets.wheels = ResetSceneWheels();
            LARECOMP_APP_INFO("[scene] reset {} stationary wheels for capture (all scene cars: {})",
                              g.capture_resets.wheels.count, g.capture_resets.wheels.all);
            if (mcla::gpu::Enabled()) g.capture_env = refresh.Request();
        }
        if (refresh.Pending(g.capture_env)) why = "the environment map had no resolved products";
    }
    if (!why.empty()) {
        if (NowMs() - g.capture_wait_since <= kReadyGateMaxMs) return false;
        std::string player_why;
        if (capture::RefuseUnsettledPlayer(true, ScenePlayerPlacementSettled(&player_why))) {
            g.capture_error = player_why;
            return false;
        }
        refresh.Abandon(g.capture_env);
        LARECOMP_APP_WARN("[scene] proceeding with capture after {} s: {}", kReadyGateMaxMs / 1000, why);
    }
    const uint64_t resets = why.empty() ? refresh.Resets(g.capture_env) : 0;
    g.capture_resets.environment_epoch = g.capture_env;
    g.capture_resets.environment_map = (resets & env::kEnvironment) != 0;
    g.capture_resets.car_reflection_history = (resets & env::kCarReflection) != 0;
    g.capture_resets.ssr_history = (resets & env::kSsr) != 0;
    g.capture_wait_since = 0;
    g.capture_ready = true;
#endif
    return true;
}

SceneCaptureResets ConsumeSceneCaptureResets() {
    return std::exchange(g.capture_resets, {});
}

struct ScenePauseServiced {};

ScenePauseServiced ServiceScenePause() {
    uint8_t* base = Membase();
    const uint32_t manager = base ? R32(base, kPauseStatePtr) : 0;
    if (manager) {
        const WorldPauseTimeout timeout = g_world_pause.AdvanceManagerWait(base[manager + 4] != 0);
        if (timeout == WorldPauseTimeout::kPause)
            LARECOMP_APP_WARN("[scene] pause request was not acknowledged; releasing the scene pause lease");
        else if (timeout == WorldPauseTimeout::kResume)
            LARECOMP_APP_WARN("[scene] resume request was not acknowledged; releasing the scene pause lease");
        if (g_world_pause.ReleasePending()) {
            ServiceScenePauseRelease(g_world_pause, base[manager + 4] != 0, GamePaused(base),
                                     [&](WorldPauseRequest request) { return DispatchWorldPauseRequest(request, base); });
        }
    }
    return {};
}

void TickSceneBody(ScenePauseServiced) {
    scenery::SetUpdateTime(scenery::kGameTime);
    statelog::Tick();  // the per-update state log (mcla_state_log or a scene's `statelog on`): the row is the state after the update before; one string test when off
#if defined(LARECOMP_HAS_GPU)
    const unsigned cycles = g_preset_cycles.exchange(0, std::memory_order_acquire);
    if (cycles && !ScenePresetWarming() && !g.preset.take && !CaptureTakeActive()) {
        const bool rt = gfx::Available(gfx::Preset::kEnhancedRt);
        auto next = gfx::Current();
        const unsigned count = 1 + (cycles - 1) % (rt ? 3u : 2u);
        for (unsigned i = 0; i < count; ++i) next = gfx::NextNamed(next, rt);
        SceneSetPresetPreview(next);
    }
#endif
    const std::string& want = g_want.Wanted();
    if (want.empty()) {
        g_director_load.clear();
        g_capture_load = false;
        g_hold_load.clear();
        if (g.armed) Disarm("mcla_scene was cleared");
        if (g_racer_hold.releasing) ApplyRacers(-1, Membase());
        return;
    }
    uint8_t* base = Membase();
    if (!base) return;
    if (!g.armed || want != g.requested) Arm(want);
    if (!g_director_load.empty()) {
        g.capture_warmup = want == g_director_load && g_capture_load;
        g_director_load.clear();
        g_capture_load = false;
    }
    bool staged_load = false;
    if (!g_hold_load.empty()) {
        staged_load = want == g_hold_load;
        if (staged_load) {
            SceneHold(true, false);
            g.dir_staged_start = true;
            g.dir_pin = -1.0;
        }
        g_hold_load.clear();
    }
    PollFile();
    if (g.have_scene) Step(base, staged_load);
    if (g_racer_hold.releasing) ApplyRacers(-1, base);
}

void TickScene() {
    TickSceneBody(ServiceScenePause());
}

SceneState CurrentSceneState() {
    if (!g.armed) return g_want.IsSet() ? SceneState::kPending : SceneState::kOff;
    return g.state;
}

const char* SceneStateName(SceneState state) {
    switch (state) {
        case SceneState::kOff: return "off";
        case SceneState::kPending: return "pending";
        case SceneState::kWaiting: return "waiting";
        case SceneState::kRunning: return "running";
        case SceneState::kFinished: return "finished";
        case SceneState::kFailed: return "failed";
    }
    return "?";
}

bool SceneDone() {
    const SceneState s = CurrentSceneState();
    return s == SceneState::kFinished || s == SceneState::kFailed;
}

double SceneTime() {
    return g.armed && g.have_scene ? g.clock.time() : 0.0;
}

std::string SceneFilePath() {
    return g.armed && g.have_scene ? g.path : std::string();
}

std::string SceneName() {
    return g.armed && g.have_scene ? g.scene.name : std::string();
}

bool SampleGameState(GameStateSample* out) {
    *out = GameStateSample{};
    const uint8_t* base = Membase();
    if (!base) return false;
    out->hour = TimeOfDay_GetHour();
    out->time_scale = RF(base, kGuestTimeScale);
    out->dt = RF(base, kGuestScaledDelta);
    out->dt_unscaled = RF(base, kGuestUnscaledDelta);
    out->paused = EnginePaused(base);
    out->player = PlayerRacer(base);
    out->world_ready = R32(base, kAmbientMgrPtr) != 0 && out->player != 0;
    if (out->player != 0) {
        const uint32_t entity = R32(base, out->player + kRacerEntityAt);
        const uint32_t matrix = entity ? R32(base, entity + kEntityMatrixAt) : 0;
        if (matrix != 0) {
            for (int i = 0; i < 16; ++i) out->matrix[i] = RF(base, matrix + 16 + 4 * static_cast<uint32_t>(i));
            out->has_matrix = true;
        }
    }
    return true;
}

bool RegisterTrackApplier(const TrackApplier* applier) {
    if (!applier || g_applier_count >= kMaxAppliers) return false;
    g_appliers[g_applier_count++] = applier;
    return true;
}

// ---------------------------------------------------------------- the Director's handles

namespace {
FileStamp CurrentStamp() {
    const std::filesystem::path p = PathFromUtf8(g.path);
    std::error_code ec;
    FileStamp stamp;
    stamp.exists = std::filesystem::is_regular_file(p, ec);
    if (stamp.exists) {
        stamp.size = static_cast<uint64_t>(std::filesystem::file_size(p, ec));
        stamp.mtime = static_cast<int64_t>(std::filesystem::last_write_time(p, ec).time_since_epoch().count());
    }
    return stamp;
}
}  // namespace

const SpotTable* SceneSpotTable() {
    return g.armed ? &g.spots.table : nullptr;
}

const Scene* LoadedScene() {
    return g.armed && g.have_scene ? &g.scene : nullptr;
}

SceneTransport GetSceneTransport() {
    SceneTransport t;
    t.state = CurrentSceneState();
    if (!g.armed || !g.have_scene) return t;
    t.t = g.clock.time();
    t.duration = g.scene.Duration();
    t.held = g.transport_hold.held;
    t.frozen = g.transport_hold.frozen;
    t.pending_steps = g.transport_hold.pending_steps;
    t.pinned = g.dir_pin >= 0.0;
    t.holding_for_ready = (!g.ready_open || ScenePresetWarming()) && g.clock.state() == SceneClock::State::kRunning;
    t.updates = g.updates;
    return t;
}

void SceneHold(bool hold, bool freeze_world) {
    if (!g.armed) return;
    g.dir_staged_start = false;
    if (!hold) g.dir_pin = -1.0;
    TransitionSceneHold(g.transport_hold, SceneHoldTransition::kHold, hold, freeze_world, 0,
                        [] { ReconcileTransportPause(); });
}

void SceneSeekTo(double t, bool freeze_world) {
    if (!g.armed || !g.have_scene) return;
    t = std::max(0.0, t);
    if (g.scene.Duration() >= 0.0) t = std::min(t, g.scene.Duration());
    if (g.state == SceneState::kFinished) {  // handed back: it has to run again before it can show a time
        SceneRestartAt(t);
        TransitionSceneHold(g.transport_hold, SceneHoldTransition::kSeek, false, freeze_world, 0,
                            [] { ReconcileTransportPause(); });
        return;
    }
    TransitionSceneHold(g.transport_hold, SceneHoldTransition::kSeek, false, freeze_world, 0,
                        [] { ReconcileTransportPause(); });
    g.dir_staged_start = false;
    g.dir_pin = t;
#if defined(LARECOMP_HAS_GPU)
    g.preset.preview.reset();
#endif
    if (g.clock.state() == SceneClock::State::kRunning) g.clock.SetTime(t, g.scene.Duration());
}

void SceneStepUpdates(int updates) {
    if (!g.armed || !g.have_scene || updates < 1) return;
    g.dir_staged_start = false;
    g.dir_pin = -1.0;
    TransitionSceneHold(g.transport_hold, SceneHoldTransition::kStep, false, false, std::min(updates, 100000),
                        [] { ReconcileTransportPause(); });
}

void SceneRestartAt(double t) {
    if (!g.armed || !g.have_scene) return;
    uint8_t* base = Membase();
    g.dir_staged_start = false;
#if defined(LARECOMP_HAS_GPU)
    g.preset.preview.reset();
#endif
    RestartSceneHold(g.transport_hold, t > 0.0, [&](bool keep_pause) {
        Restart("the Director", base && WorldReady(base), keep_pause);
        g.dir_pin = t > 0.0 ? t : -1.0;
    }, [] { ReconcileTransportPause(); });
    if (t > 0.0 && g.clock.state() == SceneClock::State::kRunning) g.clock.SetTime(t, g.scene.Duration());
}

bool SceneSetLiveSetting(const std::string& name, const std::string& value) {
    return g.state == SceneState::kRunning && CvarRefusal(name).empty() && HoldCvar(name.c_str(), value, "Director");
}

bool SceneSetPresetPreview(std::optional<mcla::gpu::gfx_preset::Preset> preset) {
#if defined(LARECOMP_HAS_GPU)
    if (g.preset.take || CaptureTakeActive()) return false;
    if (ScenePresetWarming()) {
        if (preset) return false;
        g.preset.preview.reset();
        return true;
    }
    const PresetTrackState track = g.state == SceneState::kRunning ? EvaluatePreset(g.scene, g.clock.time()) : PresetTrackState{};
    if (!gfx::SetSessionPreset(preset ? preset : track.preset)) return false;
    g.preset.preview = preset;
    g.preset.preview_key = track.line;
    g.preset.applied = preset ? preset : track.preset;
    g.preset.active = g.preset.applied.has_value();
    return true;
#else
    return false;
#endif
}

void SceneSetPresetLabel(std::optional<bool> visible) {
#if defined(LARECOMP_HAS_GPU)
    g.preset.label = visible;
    const bool authored = g.state == SceneState::kRunning && EvaluatePreset(g.scene, g.clock.time()).label;
    g_preset_label.store(visible.value_or(authored), std::memory_order_release);
#endif
}

bool ScenePresetLabelVisible() {
#if defined(LARECOMP_HAS_GPU)
    return g_preset_label.load(std::memory_order_acquire);
#else
    return false;
#endif
}

bool ScenePresetActive() {
#if defined(LARECOMP_HAS_GPU)
    return g.preset.active;
#else
    return false;
#endif
}

bool ScenePresetWarming() {
#if defined(LARECOMP_HAS_GPU)
    return g.preset.warm != 0;
#else
    return false;
#endif
}

void SceneRequestPresetCycle() {
#if defined(LARECOMP_HAS_GPU)
    g_preset_cycles.fetch_add(1, std::memory_order_release);
#endif
}

void SceneSetTakePreset(std::optional<mcla::gpu::gfx_preset::Preset> preset, unsigned warm_mask) {
#if defined(LARECOMP_HAS_GPU)
    g.preset.take = preset;
    g.preset.take_mask = warm_mask;
#endif
}

SceneTextResult SceneLoadText(const std::string& text, const char* by) {
    SceneTextResult res;
    if (!g.armed) return res;
    ParseResult r = ParseSceneText(text);
    res.diagnostics = r.diagnostics;
    res.errors = r.ErrorCount();
    LogDiagnostics(r);
    if (!r.Ok()) {
        LARECOMP_APP_ERROR("[scene] {}: {} error(s) in the text the Director gave: the scene that was loaded stays", g.file_name, r.ErrorCount());
        NoteLoaded(text, false, res.errors, false, by);
        return res;
    }
    g.watcher.Loaded(CurrentStamp());  // the Director wrote the file itself: the watcher must not read it again
    res.soft = ApplyScene(std::move(r), by);
    res.ok = true;
    NoteLoaded(text, true, 0, res.soft, by);
    return res;
}

void SceneSetWorldOverride(const WorldState& w) {
    g.dir_override = w;
    g.dir_override_on = true;
}

void SceneClearWorldOverride() {
    g.dir_override = WorldState{};
    g.dir_override_on = false;
}

WorldState SceneWorldOverride(bool* on) {
    if (on) *on = g.dir_override_on;
    return g.dir_override;
}

void SetSceneObserver(const SceneObserver* observer) {
    g_observer = observer;
}

void SetSceneReadyGate(bool (*gate)()) {
    g_ready_gate = gate;
    if (g.armed) g.ready_open = (gate == nullptr) || g.ready_open;
}

void SetSceneSoftReload(bool on) {
    g_soft_reload.store(on, std::memory_order_relaxed);
}

}  // namespace mc::cinematic

// A running scene's time scale, put into the engine timer. Midasm hook after the instruction at 0x821BDAB4 (byte read from r3+56 into r7, the one
// after the difference in r8 that MCLAFrameDelta follows) in sub_821BDA90: f13 holds the scale loaded by float read from r3+84 into f13 and is not
// touched again until the float product in f6 that makes timer + 0x60 and the float product in f0 that makes the scaled step (timer + 0x08).
// Without a scene's time scale it is one atomic load. The timer has callers on more than one thread; all of them get the scale.
void MCLATimeScaleOverride(PPCRegister& f13) {
    const float scale = mc::cinematic::g_timescale_override.load(std::memory_order_relaxed);
    if (scale >= 0.0f) f13.f64 = static_cast<double>(scale);
}

bool MCLASceneSuppressPoliceSpawn() {
    return mc::cinematic::g_police_hold.SuppressSpawn();
}

bool MCLASceneSuppressPoliceActivation(PPCRegister& value) {
    return mc::cinematic::g_police_hold.SuppressActivation(value.u8 != 0);
}

#else  // REXGLUE_HAS_XEO3_TARGET

#include <rex/ppc/context.h>

#include "scene_runtime.h"

void MCLATimeScaleOverride(PPCRegister& f13) {}
bool MCLASceneSuppressPoliceSpawn() { return false; }
bool MCLASceneSuppressPoliceActivation(PPCRegister&) { return false; }

namespace mc::cinematic {
void TickScene() {}
void SceneRequestFile(const std::string&, bool, bool) {}
bool PrepareDirectorSceneCapture(std::optional<bool>) { return true; }
SceneCaptureResets ConsumeSceneCaptureResets() { return {}; }
SceneState CurrentSceneState() { return SceneState::kOff; }
const char* SceneStateName(SceneState) { return "off"; }
bool SceneDone() { return false; }
double SceneTime() { return 0.0; }
std::string SceneFilePath() { return std::string(); }
std::string SceneName() { return std::string(); }
bool SceneWorldPauseOwned() { return false; }
bool SampleGameState(GameStateSample* out) { *out = GameStateSample{}; return false; }
bool RegisterTrackApplier(const TrackApplier*) { return false; }
const Scene* LoadedScene() { return nullptr; }
const SpotTable* SceneSpotTable() { return nullptr; }
SceneTransport GetSceneTransport() { return SceneTransport{}; }
void SceneHold(bool, bool) {}
void SceneSeekTo(double, bool) {}
void SceneStepUpdates(int) {}
void SceneRestartAt(double) {}
bool SceneSetLiveSetting(const std::string&, const std::string&) { return false; }
bool SceneSetPresetPreview(std::optional<mcla::gpu::gfx_preset::Preset>) { return false; }
void SceneSetPresetLabel(std::optional<bool>) {}
bool ScenePresetLabelVisible() { return false; }
bool ScenePresetWarming() { return false; }
bool ScenePresetActive() { return false; }
void SceneRequestPresetCycle() {}
void SceneSetTakePreset(std::optional<mcla::gpu::gfx_preset::Preset>, unsigned) {}
SceneTextResult SceneLoadText(const std::string&, const char*) { return SceneTextResult{}; }
void SetSceneSoftReload(bool) {}
void SceneSetWorldOverride(const WorldState&) {}
void SceneClearWorldOverride() {}
WorldState SceneWorldOverride(bool* on) {
    if (on) *on = false;
    return WorldState{};
}
void SetSceneObserver(const SceneObserver*) {}
void SetSceneReadyGate(bool (*)()) {}
}  // namespace mc::cinematic

#endif  // REXGLUE_HAS_XEO3_TARGET
