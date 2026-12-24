// A race that runs on under a camera that was never handed back.
//
// Players have seen the picture stay high over the start, with no HUD, while the cars race
// and the controls work. The cause is not known. This watch says in the log what is holding
// the camera, and for the one case it can end safely (the race start scene's own camera,
// stopped) it does what the camera clip does when it ends. Every race start also leaves one
// line with what holds the picture and whether the HUD is shown, and so does a HUD that stays
// off while the driving camera has the picture. The HUD is only reported: the port does not
// know who turned it off, and a player may have.
//
// RE map (default.xex):
//
//   *(0x8286D8E8)          mcCineDirector; +8 its camera, +12 the hand-back (3 = the game
//                          has it), +20 cutscene cameras off
//   camera +112 / +116     the clip (by handle / by pointer), +12 in the clip its length
//   camera +120            the clip's clock, negative when no camera runs
//   sub_823CDC90           the director's camera is in use
//   sub_823CEE48           installs a scene's camera
//   sub_823CE9E0           advances it, and ends it at the clip's length
//   sub_823CE758           ends the camera
//   sub_823CC200           asks for the game's camera back
//   *(0x8286EBF8)          the race; +3748 its clock in ms (0 at GO), +3764 running

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <cstdint>
#include <cstring>

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "mc_engine/camera/final_camera.h"
#include "mc_engine/core/logging.h"
#include "mc_engine/hooks/hooks_internal.h"
#include "mc_engine/hooks/race_camera_rule.h"
#include "settings/larecomp_settings.h"

REX_EXTERN(__imp__rex_sub_822D3030);  // cine tick
REX_EXTERN(__imp__rex_sub_823CC200);  // ask for the game camera
REX_EXTERN(__imp__rex_sub_823CE758);  // end the scene camera
REX_EXTERN(__imp__rex_sub_823CEBD8);  // advance the scene camera
REX_EXTERN(__imp__rex_sub_823CEE48);  // install a scene camera
REX_EXTERN(rex_sub_82387A18);         // is this an online session

namespace {

constexpr uint32_t kDirectorPtr = 0x8286D8E8u;
constexpr uint32_t kCineScriptPtr = 0x8286D8F0u;
constexpr uint32_t kSceneName = 0x828CD3B0u;
constexpr uint32_t kRacePtr = 0x8286EBF8u;
constexpr uint32_t kUiManagerPtr = 0x8286D8D4u;
constexpr uint32_t kUiRootPtr = 0x8286D804u;
constexpr uint32_t kNavMapPtr = 0x8286D814u;
constexpr uint32_t kReplayPtr = 0x8286EC70u;
constexpr uint32_t kMenuCameraMode = 6;

// race_camera_test
constexpr int kTestHoldIntro = 1;
constexpr int kTestMenuCamera = 2;
constexpr int kTestHideHud = 3;

bool g_intro_camera = false;  // the running scene camera came from a race start scene
bool g_holding = false;       // the test is keeping that camera
mc::race_camera::Watch g_watch;
mc::race_camera::RaceNotes g_notes;

bool GuestPointer(uint32_t p) { return p >= 0x10000u && p < 0xE0000000u; }

uint32_t Pointer(const uint8_t* base, uint32_t address) {
    const uint32_t p = ReadGuestU32(base, address);
    return GuestPointer(p) ? p : 0;
}

const char* Text(const uint8_t* base, uint32_t address) {
    return GuestPointer(address) ? reinterpret_cast<const char*>(base + address) : "";
}

bool SceneNameHas(const uint8_t* base, const char* part) {
    char name[96] = {};
    std::memcpy(name, base + kSceneName, sizeof(name) - 1);
    return std::strstr(name, part) != nullptr;
}

uint32_t SceneCamera(const uint8_t* base) {
    const uint32_t director = Pointer(base, kDirectorPtr);
    return director ? Pointer(base, director + 8) : 0;
}

void Report(const uint8_t* base, const mc::race_camera::Frame& f, uint32_t mode) {
    const uint32_t director = Pointer(base, kDirectorPtr);
    const uint32_t cine = Pointer(base, kCineScriptPtr);
    const uint32_t ui = Pointer(base, kUiManagerPtr);
    const uint32_t warper = ui ? ui + 0x51240u : 0;
    const uint32_t root = Pointer(base, kUiRootPtr);
    const uint32_t logic = root ? Pointer(base, root + 52) : 0;
    const uint32_t logic_camera = root ? Pointer(base, root + 48) : 0;
    const uint32_t map = Pointer(base, kNavMapPtr);
    const uint32_t exit = map ? Pointer(base, map + 0x608) : 0;
    if (f.scene_camera)
        MC_WARN("[race-camera] {:.1f} s into the race the picture is still a cutscene camera (mode {}); please send "
                "this log with your report", f.race_ms / 1000.0, mode);
    else
        MC_WARN("[race-camera] {:.1f} s into the race the HUD is off and the picture comes through the menu camera "
                "(mode {}); if it has left your car, please send this log with your report", f.race_ms / 1000.0, mode);
    MC_INFO("[race-camera] scene '{}' intro {} director +12={} +16={} +20={} clip {:.3f} of {:.3f} s",
            Text(base, kSceneName), f.intro_scene, director ? ReadGuestU32(base, director + 12) : 0,
            director ? ReadGuestU32(base, director + 16) : 0, director ? base[director + 20] : 0,
            f.clip_time, f.clip_length);
    MC_INFO("[race-camera] cine +288={} +292={} +293={}; warper state {} transition {:08X} pending {:08X}",
            cine ? base[cine + 288] : 0, cine ? base[cine + 292] : 0, cine ? base[cine + 293] : 0,
            warper ? ReadGuestU32(base, warper + 288) : 0, warper ? ReadGuestU32(base, warper + 296) : 0,
            warper ? ReadGuestU32(base, warper + 300) : 0);
    MC_INFO("[race-camera] ui camera active {} released {} hidden {}",
            logic_camera ? base[logic_camera + 0x51381] : 0, logic_camera ? base[logic_camera + 0x51382] : 0,
            ui ? base[ui + 0x5137E] : 0);
    MC_INFO("[race-camera] ui phase {}; map flags {:X}, its transition '{}' flags {:X} done {}",
            logic ? ReadGuestU32(base, logic + 263100) : 0u, map ? ReadGuestU32(base, map + 16) : 0u,
            exit ? Text(base, ReadGuestU32(base, exit + 20)) : "", exit ? ReadGuestU32(base, exit + 16) : 0u,
            exit ? base[exit + 68] : 0);
}

uint32_t WarperOf(const uint8_t* base) {
    const uint32_t ui = Pointer(base, kUiManagerPtr);
    return ui ? ui + 0x51240u : 0;
}

void Note(const uint8_t* base, const mc::race_camera::Frame& f, uint32_t mode, const mc::race_camera::Notes& notes) {
    if (!notes.start && !notes.hud_off) return;
    const uint32_t warper = WarperOf(base);
    const char* holder = f.own_camera ? "one of the port's cameras"
                         : f.scene_camera ? "the cutscene director"
                         : f.menu_camera  ? "a menu camera"
                                          : "the game";
    const char* hud = f.hud == mc::race_camera::Hud::kOn    ? "on"
                      : f.hud == mc::race_camera::Hud::kOff ? "off"
                                                            : "unknown";
    MC_INFO("[race-camera] {}: camera mode {}, held by {}; warper state {} transition {:08X}; HUD {}{}{}",
            notes.hud_off ? "the HUD has been off for 3 s under the driving camera" : "3 s into the race", mode,
            holder, warper ? ReadGuestU32(base, warper + 288) : 0, warper ? ReadGuestU32(base, warper + 296) : 0,
            hud, f.paused ? "; paused" : "", f.replay ? "; replay" : "");
}

void Look(PPCContext& ctx, uint8_t* base) {
    mc::race_camera::Frame f;
    f.dt = ReadGuestF32(base, kGuestFrameDelta);
    const uint32_t race = Pointer(base, kRacePtr);
    f.race_running = race && base[race + 3764] != 0;
    f.race_ms = race ? static_cast<int32_t>(ReadGuestU32(base, race + 3748)) : 0;
    if (!f.race_running || f.race_ms < mc::race_camera::kRaceMs) {
        g_watch.Look(f);
        g_notes.Look(f);
        return;
    }
    if (larecomp::settings::race_camera_test.Get() == kTestHideHud) HideGuestHud(base);
    const int shown = GuestHudShown(base);
    f.hud = shown < 0 ? mc::race_camera::Hud::kUnknown
            : shown   ? mc::race_camera::Hud::kOn
                      : mc::race_camera::Hud::kOff;
    const GuestMenuView view = ReadGuestMenuView(base);
    f.paused = view.paused;
    f.photo = view.photo;
    const uint32_t replay = Pointer(base, kReplayPtr);
    f.replay = replay && (base[replay + 2620] & 0x08) != 0;
    PPCContext probe = ctx;
    rex_sub_82387A18(probe, base);
    f.online = (probe.r3.u32 & 0xFF) != 0;
    // Only the Director's free and scene cameras say so; the player's cockpit and hood views leave
    // this at the game's, so the watch stays on for them.
    f.own_camera = mc::final_camera::CurrentPlayerCarView() != mc::final_camera::PlayerCarView::kGame;

    mc::final_camera::Pose pose;
    double age = 0.0;
    // The pose is published once an update; its wall-clock age is left alone, so a hitch does not
    // read as another camera.
    const uint32_t mode = mc::final_camera::Latest(&pose, &age) ? pose.mode : 0;
    f.menu_camera = mode == kMenuCameraMode || larecomp::settings::race_camera_test.Get() == kTestMenuCamera;

    const uint32_t director = Pointer(base, kDirectorPtr);
    const uint32_t camera = SceneCamera(base);
    if (director && camera) {
        f.clip_time = ReadGuestF32(base, camera + 120);
        f.scene_camera = base[director + 20] == 0 && ReadGuestU32(base, director + 12) != 3 && f.clip_time >= 0.0f;
        const uint32_t handle = Pointer(base, camera + 112);
        const uint32_t clip = handle ? Pointer(base, handle + 16) : Pointer(base, camera + 116);
        f.clip_length = clip ? ReadGuestF32(base, clip + 12) : 0.0f;
    }
    f.intro_scene = g_intro_camera;

    Note(base, f, mode, g_notes.Look(f));
    if (larecomp::settings::race_camera_test.Get() == kTestMenuCamera) f.hud = mc::race_camera::Hud::kOff;
    const mc::race_camera::Action action = g_watch.Look(f);
    if (action.report) Report(base, f, mode);
    if (!action.give_back || !larecomp::settings::race_camera_return.Get()) return;

    MC_WARN("[race-camera] the race start camera stopped; giving the camera back to the game");
    g_holding = false;
    ctx.r3.u64 = camera;
    __imp__rex_sub_823CE758(ctx, base);
    ctx.r3.u64 = director;
    ctx.r4.u64 = 1;
    ctx.r5.u64 = 0;  // as the clip's own end asks for it (sub_823D74F0)
    __imp__rex_sub_823CC200(ctx, base);
}

}  // namespace

extern "C" REX_FUNC(rex_sub_822D3030) {
    __imp__rex_sub_822D3030(ctx, base);
    const PPCContext saved = ctx;
    Look(ctx, base);
    ctx = saved;
}

extern "C" REX_FUNC(rex_sub_823CEE48) {
    g_intro_camera = SceneNameHas(base, "racestart");
    g_holding = g_intro_camera && larecomp::settings::race_camera_test.Get() == kTestHoldIntro;
    if (g_holding) MC_WARN("[race-camera] test: keeping this race start camera");
    __imp__rex_sub_823CEE48(ctx, base);
}

// The three below only differ from the game's own under race_camera_test = 1.
extern "C" REX_FUNC(rex_sub_823CEBD8) {
    const uint32_t camera = SceneCamera(base);
    if (g_holding && camera && ReadGuestF32(base, camera + 120) >= 5.0f) return;
    __imp__rex_sub_823CEBD8(ctx, base);
}

extern "C" REX_FUNC(rex_sub_823CE758) {
    if (g_holding) return;
    __imp__rex_sub_823CE758(ctx, base);
}

extern "C" REX_FUNC(rex_sub_823CC200) {
    if (g_holding) return;
    __imp__rex_sub_823CC200(ctx, base);
}
#endif  // REXGLUE_HAS_XEO3_TARGET
