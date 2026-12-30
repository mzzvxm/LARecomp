#ifndef REXGLUE_HAS_XEO3_TARGET
//
// Live time of day.
//
// RE map (default.xex):
//
//   dword_8287E26C          mcLightingManager instance.
//   sub_822F1DB0(mgr)       Its per-frame time-of-day update — hooked here.
//   sub_822F1518(mgr,h,r)   Graphics_WarpToTimeOfDay(hour, rate): sets the
//                           target and raises the warp flag.
//   sub_822F10D0(mgr)       Graphics_GetTimeOfDay. Reads +14540 on the update
//                           thread and the published slot on the render thread.
//   sub_82304F20            Graphics_GetAndSetAutoUpdateTimeOfDay: swaps the
//                           auto-advance byte.
//
//   Fields on mcLightingManager:
//     +14540 (0x38CC) float  current time of day, hours 0..24
//     +14545 (0x38D1) byte   auto-advance enabled
//     +14548 (0x38D4) float  advance/warp rate, hours per second
//     +14552 (0x38D8) byte   a warp is in progress
//     +14556 (0x38DC) float  warp target hour
//
//   The stock auto-advance rate is picked by the hour (sub_822F1DB0):
//     <= 4.5 or >= 19.0  -> 0.00556 h/s   (night, ~3 min per hour)
//     < 7.0  or >= 16.0  -> 0.00278 h/s   (dawn/dusk, ~6 min per hour)
//     otherwise          -> 0.00833 h/s   (midday, ~2 min per hour)
//
//   The menu's own presets (tune/ui/userinterface.sc.xml, TodMenu) call
//   garage.ChangeTOD with: sunrise 6.0, afternoon 16.75, sunset 17.4,
//   night 23.5 — useful reference points for the cvar.
//
// Registered as a midasm hook in larecomp_config.toml:
//   0x822C2858  Hook_TimeOfDayBeforeFog
//   0x822E8BA8/0x822E8A78 weather update/snap, 0x822F1518 warp, 0x82260FA4 restore
//   0x822F1DB0  Hook_TimeOfDay  (r3)
//

#include "settings/larecomp_settings.h"
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>
#include <rex/kernel/title_runtime.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <utility>

#include "gpu/menu_world.h"
#include "gpu/world_clock.h"
#include "larecomp_log.h"
#include "mc_engine/core/config_save.h"
#include "real_weather.h"
#include "time_of_day.h"
#include "time_of_day_rules.h"
#include "larecomp_guest.h"

namespace {

constexpr uint32_t kLightingMgrPtr = 0x8287E26C;  // mcLightingManager global
constexpr uint32_t kTodCurrent = 14540;  // float, hours
constexpr uint32_t kTodAuto = 14545;     // byte
constexpr uint32_t kGarageLight = 14546; // byte: the TODGarage<sky> light sets (sub_82205248)
constexpr uint32_t kTodRate = 14548;     // float, hours per second
constexpr uint32_t kTodWarping = 14552;  // byte
constexpr uint32_t kTodTarget = 14556;   // float, hours

uint32_t ReadU32(const uint8_t* base, uint32_t addr) {
    uint32_t v;
    std::memcpy(&v, base + addr, sizeof(v));
    return __builtin_bswap32(v);
}

void WriteU32(uint8_t* base, uint32_t addr, uint32_t v) {
    v = __builtin_bswap32(v);
    std::memcpy(base + addr, &v, sizeof(v));
}

float ReadF32(const uint8_t* base, uint32_t addr) {
    uint32_t v = ReadU32(base, addr);
    float f;
    std::memcpy(&f, &v, sizeof(f));
    return f;
}

void WriteF32(uint8_t* base, uint32_t addr, float f) {
    uint32_t v;
    std::memcpy(&v, &f, sizeof(v));
    WriteU32(base, addr, v);
}

// ── Weather ───────────────────────────────────────────────────────────
//
//   dword_8287E134  current weather index
//   byte_8287E138   automatic weather change
//   0x827E1B00      name table: 0 Nice, 1 Cloudy, 2 Stormy, 3 Foggy
//   0x827E1B30..3C  blend weights, one-hot on the current index
//   sub_822E8A78    snaps those weights — what Weather_SetCurrentWeather(i, 1)
//                   calls. Replicated below rather than called, so no guest
//                   call is needed from the hook.
//   dword_8288B9F0  render buffer index; the per-buffer copy of the weights
//                   lives at 0x827E1B10 + 16*buffer.

constexpr uint32_t kWeatherIndex = 0x8287E134;
constexpr uint32_t kWeatherAuto = 0x8287E138;
constexpr uint32_t kWeatherWeights = 0x827E1B30;
constexpr uint32_t kWeatherWeightsBuf = 0x827E1B10;
constexpr uint32_t kRenderBufferIndex = 0x8288B9F0;

int64_t NowMs() {
    return static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

constexpr const char* kWeatherNames[] = {"nice", "cloudy", "stormy", "foggy"};

int WeatherNameToIndex(const std::string& name) {
    for (int i = 0; i < 4; ++i) {
        if (name == kWeatherNames[i]) return i;
    }
    return -1;  // "game" / "real" / anything else
}

void SnapWeather(uint8_t* base, int idx) {
    uint32_t buf = ReadU32(base, kRenderBufferIndex);
    for (int i = 0; i < 4; ++i) {
        float w = (i == idx) ? 1.0f : 0.0f;
        WriteF32(base, kWeatherWeights + 4 * i, w);
        WriteF32(base, kWeatherWeightsBuf + 16 * buf + 4 * i, w);
    }
}

// Last manager seen by the hook, so the accessors below work off-thread.
std::atomic<uint32_t> g_mgr{0};
// Hour requested by a menu-camera shot, renewed every frame while it applies.
std::atomic<int> g_shot_hour_milli{-1};
// Same, for the sky.
std::atomic<int> g_shot_weather{-1};
// A running scene's hour and sky (TimeOfDay_SceneHour / Weather_SceneIndex): channels of their own that outrank the menu
// shot's and every cvar, and that only the scene runner touches. menu_camera.cpp releases the shot's pair on every
// gameplay frame; a scene sharing that pair never got an hour or a sky into the game.
std::atomic<int> g_scene_hour_milli{-1};
std::atomic<int> g_scene_weather{-1};

// One sample on the update thread. Both fog and the later clock update use
// this decision even if a live setting changes between the two hooks.
struct FramePin {
    uint32_t manager = 0;
    float previous_hour = -1.0f;
    float hour = -1.0f;
    bool hold = false;
    bool from_scene = false;
};
FramePin g_frame_pin;

float RealTimeHour() {
    if (!larecomp::settings::time_of_day_realtime.Get()) return -1.0f;
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    return static_cast<float>(tm.tm_hour) + static_cast<float>(tm.tm_min) / 60.0f +
           static_cast<float>(tm.tm_sec) / 3600.0f;
}

}  // namespace

int Weather_GetIndex() {
    auto* base = larecomp::guest::Membase();
    if (!base) return -1;
    int idx = static_cast<int>(ReadU32(base, kWeatherIndex));
    return (idx >= 0 && idx < 4) ? idx : -1;
}

bool Weather_GetWeights(float out_weights[4]) {
    out_weights[0] = out_weights[1] = out_weights[2] = out_weights[3] = 0.0f;
    auto* base = larecomp::guest::Membase();
    if (!base) return false;
    float sum = 0.0f;
    for (int i = 0; i < 4; ++i) {
        float w = ReadF32(base, kWeatherWeights + 4 * i);
        if (!std::isfinite(w) || w < 0.0f) w = 0.0f;
        out_weights[i] = w;
        sum += w;
    }
    if (sum > 1e-4f) {
        const float inv = 1.0f / sum;
        for (int i = 0; i < 4; ++i) out_weights[i] *= inv;
        return true;
    }
    const int idx = Weather_GetIndex();
    if (idx >= 0 && idx < 4) {
        out_weights[idx] = 1.0f;
        return true;
    }
    return false;
}

void Weather_RequestIndex(int index) {
    g_shot_weather.store(index >= 0 && index < 4 ? index : -1,
                         std::memory_order_relaxed);
}

void Weather_SceneIndex(int index) {
    g_scene_weather.store(index >= 0 && index < 4 ? index : -1,
                          std::memory_order_relaxed);
}

const char* Weather_IndexToName(int index) {
    return (index >= 0 && index < 4) ? kWeatherNames[index] : nullptr;
}

int Weather_NameToIndex(const char* name) {
    return name ? WeatherNameToIndex(std::string(name)) : -1;
}

float TimeOfDay_GetHour() {
    auto* base = larecomp::guest::Membase();
    if (!base) return -1.0f;
    // Read the manager from its global rather than from whatever the hook last
    // saw: the menu-camera hook can run before the lighting update on a frame,
    // and did — that is why recorded shots came out with no hour.
    uint32_t mgr = ReadU32(base, kLightingMgrPtr);
    if (mgr < 0x10000u) mgr = g_mgr.load(std::memory_order_relaxed);
    if (mgr < 0x10000u) return -1.0f;
    return ReadF32(base, mgr + kTodCurrent);
}

void TimeOfDay_RequestHour(float hour) {
    g_shot_hour_milli.store(hour < 0.0f ? -1 : static_cast<int>(hour * 1000.0f),
                            std::memory_order_relaxed);
}

void TimeOfDay_SceneHour(float hour) {
    g_scene_hour_milli.store(hour < 0.0f ? -1 : static_cast<int>(hour * 1000.0f),
                             std::memory_order_relaxed);
}

namespace {

// The game's day while something of ours holds the hour. Update thread only, scripts included.
larecomp::tod::HeldDay g_held_day;
// The last hour the setting was given while the day ran by itself.
float g_followed_hour = -1.0f;
bool g_hour_picked = false;

struct { bool forced = false; uint8_t saved_auto = 1; int forced_idx = -1; } g_sky;
larecomp::tod::ForcedSkyLog g_sky_log;
larecomp::tod::SceneTakeover g_sky_takeover, g_hour_takeover;
uint32_t g_hour_manager = 0;
float g_last_held_hour = -1.0f;
struct WantedSky { int index = -1; bool real = false; bool garage = false; };
WantedSky ResolveWantedSky(uint8_t* base, uint32_t mgr) {
    WantedSky out;
    const std::string setting = larecomp::settings::weather.Get();
    out.real = setting == "real";
    const int setting_index = out.real ? -1 : WeatherNameToIndex(setting);
    const int real_index = out.real ? RealWeather_GetIndex() : -1;
    const int scene_index = g_scene_weather.load(std::memory_order_relaxed);
    const int shot_index = g_shot_weather.load(std::memory_order_relaxed);
    out.garage = mgr >= 0x10000u && base[mgr + kGarageLight] != 0;
    out.index = larecomp::tod::ResolveSky(scene_index, shot_index, setting_index, real_index, out.real, out.garage);
    return out;
}

int HourMilli(float hour) {
    return hour >= 0.0f ? static_cast<int>(std::lround((hour > 24.0f ? 24.0f : hour) * 1000.0f)) : 0;
}
float HeldHour(bool* from_scene = nullptr) {
    const int scene = g_scene_hour_milli.load(std::memory_order_relaxed);
    if (from_scene) *from_scene = scene >= 0;
    return larecomp::tod::ResolvePin(scene, g_shot_hour_milli.load(std::memory_order_relaxed),
        larecomp::settings::time_of_day_hold.Get(), RealTimeHour,
        [] { return static_cast<float>(larecomp::settings::time_of_day.Get()); });
}

void EmitTakeover(bool hour, const larecomp::tod::TakeoverSummary& s) {
    if (hour) LARECOMP_APP_INFO("[TimeOfDay] the game set the hour to {:.2f}, the setting wants {:.2f}, {} time{} in this scene",
                                s.game / 1000.0f, s.want / 1000.0f, s.times, s.times == 1 ? "" : "s");
    else LARECOMP_APP_INFO("[Weather] the game set weather {}, the setting wants {}, {} time{} in this scene",
                           s.game, s.want, s.times, s.times == 1 ? "" : "s");
}
void NoteSkyTakeover(int game, int want) { if (const auto d = g_sky_takeover.Observe(game, want, NowMs())) EmitTakeover(false, *d); }
void TickSkyTakeover() { if (const auto d = g_sky_takeover.Tick(NowMs())) EmitTakeover(false, *d); }
void ReleaseSkyTakeover() { if (const auto d = g_sky_takeover.Release()) EmitTakeover(false, *d); }
void NoteHourTakeover(int game, int want) { if (const auto d = g_hour_takeover.Observe(game, want, NowMs())) EmitTakeover(true, *d); }
void TickHourTakeover() { if (const auto d = g_hour_takeover.Tick(NowMs())) EmitTakeover(true, *d); }
void ReleaseHourTakeover() { if (const auto d = g_hour_takeover.Release()) EmitTakeover(true, *d); }

void HoldHour(uint8_t* base, uint32_t mgr, float hour, float previous) {
    if (g_hour_manager == mgr && std::fabs(previous - g_last_held_hour) > 0.005f) {
        NoteHourTakeover(HourMilli(previous), HourMilli(hour));
    }
    WriteF32(base, mgr + kTodCurrent, hour);
    g_hour_manager = mgr;
    g_last_held_hour = hour;
    TickHourTakeover();
}
void ClearHour() { ReleaseHourTakeover(); g_hour_manager = 0; g_last_held_hour = -1.0f; }
bool ForceSkyIndex(uint8_t* base, int idx) {
    const bool was_forced = g_sky.forced;
    if (!was_forced) { g_sky.saved_auto = base[kWeatherAuto]; g_sky.forced = true; }
    base[kWeatherAuto] = 0;
    const int current = static_cast<int>(ReadU32(base, kWeatherIndex));
    if (current == idx) { g_sky.forced_idx = idx; return false; }
    if (was_forced && current != g_sky.forced_idx) NoteSkyTakeover(current, idx);
    WriteU32(base, kWeatherIndex, static_cast<uint32_t>(idx));
    g_sky.forced_idx = idx; return true;
}
void EnforceSkyWeights(uint8_t* base, int idx, bool index_written) {
    bool ok = !index_written;
    float v[4];
    for (int i = 0; ok && i < 4; ++i) v[i] = ReadF32(base, kWeatherWeights + 4 * i);
    if (ok) ok = larecomp::tod::IsOneHotSky(v, idx);
    const uint32_t buf = ReadU32(base, kRenderBufferIndex);
    for (int i = 0; ok && i < 4; ++i) v[i] = ReadF32(base, kWeatherWeightsBuf + 16 * buf + 4 * i);
    if (ok && larecomp::tod::IsOneHotSky(v, idx)) return;
    SnapWeather(base, idx);
    g_sky.forced_idx = idx;
}
void EnforceSkyBeforeFog(uint8_t* base, uint32_t mgr) {
    const WantedSky sky = ResolveWantedSky(base, mgr);
    if (sky.index < 0 || sky.garage) return;
    const bool wrote = ForceSkyIndex(base, sky.index);
    EnforceSkyWeights(base, sky.index, wrote);
}

// The player chose another TIME without holding it: the world goes there and the day runs on.
void TakePickedHour(uint8_t* base, uint32_t mgr) {
    const auto hour = larecomp::tod::PickedHour(larecomp::settings::time_of_day.Get(), g_followed_hour);
    if (!hour) return;
    g_followed_hour = *hour;
    if (std::fabs(ReadF32(base, mgr + kTodCurrent) - *hour) <= 0.005f) return;  // a hold just ended here
    WriteF32(base, mgr + kTodCurrent, *hour);
    g_hour_picked = true;
    LARECOMP_APP_INFO("[TimeOfDay] the player set the hour to {:.2f}", *hour);
}

}  // namespace

// The menu-camera request (0x822C27F4) and TickScene have already run.
// The call at 0x822C2858 leads to 0x822D9F38, which evaluates the hour-keyed
// fog (0x822E1B58) and sets the postfx constants (0x822E19B0). The stock
// clock update runs later at 0x822C2D24 and publishes to the render slot
// used by the lighting manager and prop lamps (0x8272948C).
// CHECK: regenerate the guest hook and compare the first 9H frame against
// the next on both backends, including a scene cut and a menu shot.
void Hook_TimeOfDayBeforeFog() {
    g_frame_pin = {};
    auto* base = larecomp::guest::Membase();
    if (!base) return;
    const uint32_t mgr = ReadU32(base, kLightingMgrPtr);
    if (mgr < 0x10000u) return;

    bool from_scene = false;
    const float hour = HeldHour(&from_scene);
    g_frame_pin = {mgr, -1.0f, hour, larecomp::settings::time_of_day_hold.Get(), from_scene};
    if (hour < 0.0f) { TakePickedHour(base, mgr); ClearHour(); } else {
        const float previous = ReadF32(base, mgr + kTodCurrent);
        g_frame_pin.previous_hour = previous;
        HoldHour(base, mgr, hour, previous);
    }
    EnforceSkyBeforeFog(base, mgr);
}

// mcLightingManager's per-frame time-of-day update (sub_822F1DB0). r3 = manager.
//
// With auto-advance off and no warp pending, the original body publishes the
// pin to the render slot. The unpinned day cycle still updates here.
void Hook_TimeOfDay(PPCRegister& r3) {
    FramePin frame = std::exchange(g_frame_pin, FramePin{});
    auto* base = larecomp::guest::Membase();
    if (!base) return;
    uint32_t mgr = static_cast<uint32_t>(r3.u64);
    if (mgr < 0x10000u) return;
    g_mgr.store(mgr, std::memory_order_relaxed);
    if (frame.manager != mgr) {
        // The pre-fog hook did not run in this update (a game state that skips 0x822C2858, or the first frame):
        // decide the hour here, as this hook did before the pre-fog hook existed, so the hold, the clock, a scene
        // and a menu shot keep working in every state; only the frames that pass 0x822C2858 get the fog fix.
        const int scene_hour = g_scene_hour_milli.load(std::memory_order_relaxed);
        const int shot_hour = g_shot_hour_milli.load(std::memory_order_relaxed);
        const bool hold = larecomp::settings::time_of_day_hold.Get();
        const float hour = larecomp::tod::ResolvePin(scene_hour, shot_hour, hold,
            RealTimeHour, [] { return static_cast<float>(larecomp::settings::time_of_day.Get()); });
        frame = {mgr, hour >= 0.0f ? ReadF32(base, mgr + kTodCurrent) : -1.0f, hour, hold, scene_hour >= 0};
        static uint32_t s_fallbacks = 0;
        if (++s_fallbacks == 1 || s_fallbacks == 600) {
            LARECOMP_APP_INFO("[TimeOfDay] the clock update ran without the pre-fog hook ({} time(s) so far): the hour was decided here", s_fallbacks);
        }
    }
    const bool same_manager = frame.manager == mgr;
    const bool want_pin = same_manager && frame.hour >= 0.0f;

    if (want_pin) HoldHour(base, mgr, frame.hour, ReadF32(base, mgr + kTodCurrent));
    else ClearHour();

    // ── Weather ───────────────────────────────────────────────────────
    {
        const WantedSky sky = ResolveWantedSky(base, mgr);
        RealWeather_SetEnabled(sky.real);

        // A shot's sky outranks the cvar, same contract as its hour; a running
        // scene's outranks the shot's.
        const int scene_wx = g_scene_weather.load(std::memory_order_relaxed);
        static bool s_scene_sky = false;
        if ((scene_wx >= 0) != s_scene_sky) {
            s_scene_sky = scene_wx >= 0;
            LARECOMP_APP_INFO("[Weather] a scene {} the sky{}", s_scene_sky ? "sets" : "lets go of",
                              s_scene_sky ? "" : ": the weather setting again");
        }

        // A garage is lit as Nice whatever the sky outside: the game writes
        // the index back to 0 every frame there (Weather_SetCurrentWeather,
        // loc_822E9098, picks the TODGarage<sky> set), so the console never
        // shows a garage under another sky. Forcing ours over it swapped the
        // two every frame and lit the garage with the outdoor set: the
        // foggy/stormy flashbang.
        // Nothing is written while the garage light is on; on the way out the
        // index differs from ours again and the check below forces it once.
        static bool s_garage = false;
        // The renderer names the garage by this byte (its effects log line) and leaves the sun shafts out of
        // an interior with no sky: a hint, one atomic store.
        mcla::gpu::menu_world::SetGarageLighting(sky.garage);
        if (sky.garage != s_garage) {
            s_garage = sky.garage;
            LARECOMP_APP_INFO("[Weather] garage lighting {}: {}", sky.garage ? "on" : "off",
                              sky.garage ? "the game's own sky until it ends"
                                     : "the requested sky again");
        }

        if (sky.index < 0) {
            if (g_sky.forced) {
                base[kWeatherAuto] = g_sky.saved_auto;
                g_sky.forced = false;
                g_sky.forced_idx = -1;
                g_sky_log.Released();
            }
            ReleaseSkyTakeover();
        } else if (sky.garage) {
            // The game's sky (see above).
            if (g_sky.forced) g_sky.forced_idx = static_cast<int>(ReadU32(base, kWeatherIndex));
            ReleaseSkyTakeover();
        } else {
            const bool wrote = ForceSkyIndex(base, sky.index);
            EnforceSkyWeights(base, sky.index, wrote);
            if (g_sky_log.Changed(sky.index)) LARECOMP_APP_INFO("[Weather] forced to index {}", sky.index);
            TickSkyTakeover();
        }
    }

    // The renderer gets this update's hour (including the pin before fog) and enforced sky.
    mcla::gpu::world_clock::Publish(ReadF32(base, mgr + kTodCurrent), static_cast<int32_t>(ReadU32(base, kWeatherIndex)));

    static bool s_first = true;
    if (s_first) {
        s_first = false;
        LARECOMP_APP_INFO("[TimeOfDay] hook live, mgr=0x{:08X}, world at {:.2f}h",
                          mgr, want_pin ? frame.previous_hour : ReadF32(base, mgr + kTodCurrent));
    }

    const bool from_scene = want_pin && frame.from_scene;
    static bool s_scene_hour = false;
    if (from_scene != s_scene_hour) {
        s_scene_hour = from_scene;
        LARECOMP_APP_INFO("[TimeOfDay] a scene {} the hour{}", s_scene_hour ? "sets" : "lets go of",
                          s_scene_hour ? "" : ": the hold, the clock or the day cycle again");
    }
    // The cvar tracks the world whenever it is not the thing driving it: boot at
    // 15h and it reads 15, drive until 18h and it reads 18. So arming the hold
    // needs no separate seeding — the value is already the current hour — and
    // releasing it lets the cycle carry on from wherever you left it.
    if (same_manager && !frame.hold && !larecomp::settings::time_of_day_hold.Get()) {
        static int64_t s_next_mirror_ms = 0;
        if (!want_pin) TakePickedHour(base, mgr);  // for an update without the pre-fog hook
        int64_t now_ms = NowMs();
        float current = want_pin ? frame.previous_hour : ReadF32(base, mgr + kTodCurrent);
        if (now_ms >= s_next_mirror_ms && current >= 0.0f && current < 24.0f &&
            (g_followed_hour < 0.0f || std::fabs(current - g_followed_hour) > 0.005f)) {
            s_next_mirror_ms = now_ms + 200;
            g_followed_hour = current;
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.4f", current);
            larecomp::cvar::SetFlagByName("time_of_day", buf);
            // The mirror is the world's hour, not the player's choice: a settings
            // save leaves it out (it only matters while the hold is on, and then
            // this does not run).
            larecomp::NoteStartupCvar("time_of_day");
        }
    }

    if (!want_pin) {
        // The auto-advance byte is the game's, not ours. Pinning an hour clears it,
        // so it has to be put back the moment we stop pinning — otherwise the day
        // cycle stays dead for the rest of the session and every later request to
        // just rescale it silently does nothing, because there is no advance left to
        // scale. That is exactly what made time_of_day_speed look broken.
        if (const auto runs = g_held_day.Release(mgr)) {
            base[mgr + kTodAuto] = *runs ? 1 : 0;  // hand the day cycle back
            LARECOMP_APP_INFO("[TimeOfDay] the hour is no longer held: the day {}", *runs ? "runs on" : "stands still, as the game wants it here");
        }

        // Rescale the game's own cycle. Rather than guess at the frame time and
        // the rate it will pick, measure what it actually advanced last frame and
        // add the missing share on top. Self-calibrating, and speed 0 lands on a
        // clean freeze because the extra is exactly minus the step.
        double speed = larecomp::settings::time_of_day_speed.Get();
        static float s_prev = -1.0f;
        if (std::exchange(g_hour_picked, false)) s_prev = -1.0f;  // the jump is not a step of the cycle
        float now = ReadF32(base, mgr + kTodCurrent);
        if (speed != 1.0 && s_prev >= 0.0f) {
            float delta = now - s_prev;
            if (delta < 0.0f) delta += 24.0f;  // wrapped past midnight
            if (delta > 0.0f && delta < 1.0f) {
                float advanced = now + static_cast<float>(delta * (speed - 1.0));
                while (advanced >= 24.0f) advanced -= 24.0f;
                while (advanced < 0.0f) advanced += 24.0f;
                WriteF32(base, mgr + kTodCurrent, advanced);
                now = advanced;
            }
        }
        s_prev = now;
        return;
    }

    g_held_day.Hold(mgr, base[mgr + kTodAuto] != 0);

    // Keep the hour sampled before fog through the stock render-slot publish.
    // The game can request a warp between the two hooks.
    const float hour = frame.hour;
    base[mgr + kTodAuto] = 0;
    base[mgr + kTodWarping] = 0;
    WriteF32(base, mgr + kTodTarget, hour);

    // A scene's ramp moves the hour every frame: its own [scene] lines say where it is.
    static float s_last = -1.0f;
    if (!from_scene && static_cast<int>(s_last * 60.0f) != static_cast<int>(hour * 60.0f)) {
        s_last = hour;
        int h = static_cast<int>(hour);
        int m = static_cast<int>((hour - h) * 60.0f);
        LARECOMP_APP_INFO("[TimeOfDay] holding at {:02d}:{:02d} ({:.2f})", h, m, hour);
    }
}

// The scripts' "turn the day on or off, and what was it?" While an hour is held they work on the game's own value.
REX_EXTERN(__imp__sub_82304F20);
extern "C" REX_FUNC(sub_82304F20) {
    const uint32_t mgr = ReadU32(base, kLightingMgrPtr);
    const bool held = mgr >= 0x10000u && g_held_day.Holds(mgr);
    if (held) base[mgr + kTodAuto] = g_held_day.Runs() ? 1 : 0;
    __imp__sub_82304F20(ctx, base);
    if (!held) return;
    g_held_day.Script(base[mgr + kTodAuto] != 0);
    base[mgr + kTodAuto] = 0;
}

void Hook_TimeOfDayAfterRestore() {
    auto* base = larecomp::guest::Membase();
    if (!base) return;
    const uint32_t mgr = ReadU32(base, kLightingMgrPtr);
    if (mgr < 0x10000u) return;
    const float hour = HeldHour();
    if (hour >= 0.0f) {
        const float restored = ReadF32(base, mgr + kTodCurrent);
        HoldHour(base, mgr, hour, restored);
        base[mgr + kTodAuto] = 0; base[mgr + kTodWarping] = 0;
        WriteF32(base, mgr + kTodTarget, hour);
    } else { ClearHour(); }
    const WantedSky sky = ResolveWantedSky(base, mgr);
    if (sky.index >= 0 && !sky.garage) {
        ForceSkyIndex(base, sky.index); SnapWeather(base, sky.index); g_sky.forced_idx = sky.index;
    }
}
// Write the held index before the game snaps weather weights from it.
void Hook_WeatherSnap() {
    auto* base = larecomp::guest::Membase();
    if (!base) return;
    const uint32_t mgr = ReadU32(base, kLightingMgrPtr);
    if (mgr < 0x10000u) return;
    const WantedSky sky = ResolveWantedSky(base, mgr);
    if (sky.index < 0 || sky.garage) return;
    ForceSkyIndex(base, sky.index);
}
// Hold the index and stop auto-advance before the per-frame weather update runs.
void Hook_WeatherUpdate() {
    auto* base = larecomp::guest::Membase();
    if (!base) return;
    const uint32_t mgr = ReadU32(base, kLightingMgrPtr);
    if (mgr < 0x10000u) return;
    const WantedSky sky = ResolveWantedSky(base, mgr);
    if (sky.index >= 0 && !sky.garage) ForceSkyIndex(base, sky.index);
}
// While an hour is held, count the game's warps and skip the original warp.
bool Hook_TimeOfDayWarp(PPCRegister& r3, PPCRegister& f1) {
    auto* base = larecomp::guest::Membase();
    if (!base) return false;
    const uint32_t mgr = static_cast<uint32_t>(r3.u64);
    if (mgr < 0x10000u || ReadU32(base, kLightingMgrPtr) != mgr) return false;
    const float hour = HeldHour();
    if (hour < 0.0f) return false;
    const float requested = static_cast<float>(f1.f64);
    if (std::fabs(requested - hour) > 0.005f) {
        NoteHourTakeover(HourMilli(requested), HourMilli(hour));
    }
    return true;
}

#else  // REXGLUE_HAS_XEO3_TARGET

#include <rex/ppc/context.h>

void Hook_TimeOfDayBeforeFog() {}
void Hook_TimeOfDay(PPCRegister& r3) {}
void Hook_TimeOfDayAfterRestore() {}
void Hook_WeatherSnap() {}
void Hook_WeatherUpdate() {}
bool Hook_TimeOfDayWarp(PPCRegister& r3, PPCRegister& f1) { return false; }

#endif  // REXGLUE_HAS_XEO3_TARGET
