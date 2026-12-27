// The warper: a far-away "go to garage" (or any cinematic warp) that never ends.
//
// Picking the garage from the pause menu while far from it plays a camera flight
// over the city, then the game is meant to cut inside. Sometimes it does not: the
// picture stays on the garage facade forever, the frame keeps ticking and no input
// does anything. It happens in the emulators too, and almost every time from far
// enough away.
//
// RE map (default.xex):
//
//   *(0x8286D8D4) + 0x51240   mcWarper. Its Update, sub_8221BE98(warper, dt), runs
//                             at the very end of mcUIManager::Update (sub_821FC588),
//                             after the UI state machine has stepped the frame's
//                             transitions.
//   warper+68                 current warp params; +108 the camera transition
//   warper+288                state: 26 starts the transition, 19 / 20 wait for it
//                             (20 when params+3, the cinematic warps), 29 is idle
//   warper+296 / +300         the transition being waited on; TRANSITION_COMPLETE
//                             clears +300 when it arrives
//   warper+256                id of the TRANSITION_COMPLETE event the warper listens to
//   warper+276                "the wait is over"
//   sub_82219678              picks the transition by distance: more than 2 km away
//                             is Warp_LowAltitude_FarAway_Cinematically (5.3 s),
//                             high up is Warp_HighAltitude_Cinematically
//   transition +16 & 0x80     active (vfunc 92); +76 duration (vfunc 592), +96 time
//                             (vfunc 608). SetDone (sub_82228858) deactivates it in
//                             the same step it ends, and its OnExit (sub_8222F5B8)
//                             sends TRANSITION_COMPLETE right away (sub_8268B770
//                             dispatches synchronously).
//   sub_8221B8C8              the TRANSITION_COMPLETE handler: releases +300 and the
//                             warp camera, and finalizes the warp (sub_8221B790:
//                             state 29, params back to the pool, next queued warp)
//                             -- but only when +276 is already set.
//   *(0x8286D8F0) + 293       mcCineScript's GPS-transition interlock; states 19 and
//                             20 clear it when they finish.
//
// State 20 only finishes while the transition is still active, and only when
//
//     time + dt + 0.0001 >= duration
//
// -- it predicts, one frame early, that the next step will end the transition, and
// sets +276 so the TRANSITION_COMPLETE that follows finalizes the warp. That holds
// on a fixed 1/30 s step, which is also how the duration is computed (sub_82228180
// steps the transition at 1/30 s until it is done). On real frame deltas it misses
// two ways: the step that ends the transition can be longer than the dt the warper
// predicted with, and the transition can end a few ms before the stored duration.
// Either way the warper sees it active and one frame short, the UI then ends and
// deactivates it before the warper looks again, TRANSITION_COMPLETE arrives with
// +276 still clear, the handler skips the finalize, and the warper waits in state 20
// for good. Measured on the 5.25 s flight from 7 km away: the transition steps by
// exactly the warper's dt, that dt ran from 6.5 ms to 100 ms (jumps of 16 -> 31 ms
// and 41 -> 98 ms while the new area streams in), and a natural miss ended it at
// 5.2502 s against a stored 5.2524 s, with the last check at 5.2293 + 0.0196. State
// 19 has the same shape with its own timer and half a second of slack, so it only
// needs a far longer stall to miss.
//
// Fix: after the game's own update, a state 19 / 20 transition that was running and
// is not anymore has ended. Do what the missed frame would have done -- clear the
// interlock, set +276 and state 29 -- and then run the handler, which finalizes. It
// gives up the warp's camera only for a warp that holds its own (params+7).
// sub_8221B790 finalizes a warp the handler does not take. A transition that never
// starts at all is given
// its duration plus a few seconds before the same is done.
//
// Before the flight the warper loads the place with the camera held up (states 0 to 17
// and 24). Several of those waits never end on their own. One that lasts 10 s is named
// in the log, and after 30 s the ones the game can go on from are ended (warper_wait.h).

#ifndef REXGLUE_HAS_XEO3_TARGET
#include "settings/larecomp_settings.h"
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>

#include "mc_engine/core/logging.h"
#include "mc_engine/hooks/warper_wait.h"
#include "mc_engine/menus/pause_menu.h"
#include "replay_check.h"
#include "replay_check_rules.h"

REX_EXTERN(__imp__rex_sub_8221BE98);  // mcWarper::Update
REX_EXTERN(__imp__rex_sub_8221B790);  // mcWarper finalize
REX_EXTERN(__imp__rex_sub_8221B8C8);  // mcWarper TRANSITION_COMPLETE handler

namespace {

// Guest memory is big-endian.
uint32_t ReadGuestU32(const uint8_t* base, uint32_t addr) {
    return (uint32_t(base[addr + 0]) << 24) | (uint32_t(base[addr + 1]) << 16) |
           (uint32_t(base[addr + 2]) << 8) | uint32_t(base[addr + 3]);
}

void WriteGuestU32(uint8_t* base, uint32_t addr, uint32_t val) {
    base[addr + 0] = uint8_t(val >> 24);
    base[addr + 1] = uint8_t(val >> 16);
    base[addr + 2] = uint8_t(val >> 8);
    base[addr + 3] = uint8_t(val);
}

float ReadGuestF32(const uint8_t* base, uint32_t addr) {
    const uint32_t bits = ReadGuestU32(base, addr);
    float val;
    std::memcpy(&val, &bits, sizeof(val));
    return val;
}

constexpr uint32_t kCineScriptPtr     = 0x8286D8F0;
constexpr uint32_t kCineGpsInterlock  = 293;

constexpr uint32_t kWarperParams      = 68;
constexpr uint32_t kWarperTimer       = 260;
constexpr uint32_t kWarperEventId     = 256;
constexpr uint32_t kWarperDone        = 276;
constexpr uint32_t kWarperState       = 288;
constexpr uint32_t kWarperTransition  = 296;
constexpr uint32_t kWarperPending     = 300;
constexpr uint32_t kStateWaitTimed    = 19;
constexpr uint32_t kStateWaitCinematic = 20;
constexpr uint32_t kStateIdle         = 29;

constexpr uint32_t kTransitionFlags   = 16;
constexpr uint32_t kTransitionName    = 20;
constexpr uint32_t kTransitionDur     = 76;
constexpr uint32_t kTransitionTime    = 96;
constexpr uint32_t kTransitionActive  = 0x80;

// Grace for a transition that never became active in state 19 / 20.
constexpr float kNeverStartedGrace    = 3.0f;

struct Watch {
    uint32_t transition = 0;
    bool seen_active = false;
    float waited = 0.0f;
    float last_time = 0.0f;
    float last_dt = 0.0f;
    uint32_t frames = 0;
};
Watch g_watch;

std::string TransitionName(const uint8_t* base, uint32_t transition) {
    const uint32_t p = ReadGuestU32(base, transition + kTransitionName);
    if (!p) return "<unnamed>";
    const char* s = reinterpret_cast<const char*>(base + p);
    return std::string(s, strnlen(s, 64));
}

void FinishMissedWarp(PPCContext& ctx, uint8_t* base, uint32_t warper, uint32_t transition,
                      bool never_started) {
    const float dur = ReadGuestF32(base, transition + kTransitionDur);
    const uint32_t pending = ReadGuestU32(base, warper + kWarperPending);
    if (never_started)
        MC_WARN("[warper] '{}' never started; waited {:.2f}s (duration {:.3f}s) -- finishing the warp",
                TransitionName(base, transition), g_watch.waited, dur);
    else
        MC_WARN("[warper] '{}' ended between frames: last seen at {:.3f}s of {:.3f}s with dt {:.4f} "
                "-- finishing the warp the game missed ({})",
                TransitionName(base, transition), g_watch.last_time, dur, g_watch.last_dt,
                pending ? "TRANSITION_COMPLETE not seen" : "nothing pending");

    // What states 19 and 20 do when their check fires.
    if (const uint32_t cine = ReadGuestU32(base, kCineScriptPtr)) base[cine + kCineGpsInterlock] = 0;
    base[warper + kWarperDone] = 1;
    WriteGuestU32(base, warper + kWarperState, kStateIdle);

    // Then the game's TRANSITION_COMPLETE handler, as after a normal end, also when +300 is
    // already clear. It releases the pending slot if +300 still matches, gives up the warp's
    // camera only for a warp that holds its own (params+7), finalizes because +276 is now
    // set, and marks +273.
    const uint32_t params = ReadGuestU32(base, warper + kWarperParams);
    ctx.r3.u64 = warper;
    ctx.r4.u64 = ReadGuestU32(base, warper + kWarperEventId);
    ctx.r5.u64 = transition;
    __imp__rex_sub_8221B8C8(ctx, base);
    // The handler leaves a warp it does not know alone, and that one is still ours to
    // finalize. Finalizing clears +276 and may start the next queued warp, which must
    // not be finalized here.
    if (base[warper + kWarperDone] && params && ReadGuestU32(base, warper + kWarperParams) == params) {
        ctx.r3.u64 = warper;
        __imp__rex_sub_8221B790(ctx, base);
    }
}

bool IsWaitState(uint32_t state) { return state == kStateWaitTimed || state == kStateWaitCinematic; }

void WatchWarper(PPCContext& ctx, uint8_t* base, uint32_t warper, float dt) {
    if (!IsWaitState(ReadGuestU32(base, warper + kWarperState))) {
        if (g_watch.transition && g_watch.frames)
            MC_INFO("[warper] '{}' finished normally after {} frames ({:.2f}s)",
                    TransitionName(base, g_watch.transition), g_watch.frames, g_watch.waited);
        g_watch = {};
        return;
    }
    const uint32_t transition = ReadGuestU32(base, warper + kWarperTransition);
    if (!transition) return;
    if (transition != g_watch.transition) {
        g_watch = {};
        g_watch.transition = transition;
        MC_INFO("[warper] waiting on '{}' ({:.3f}s)", TransitionName(base, transition),
                ReadGuestF32(base, transition + kTransitionDur));
    }

    const bool active = (ReadGuestU32(base, transition + kTransitionFlags) & kTransitionActive) != 0;
    const float time = ReadGuestF32(base, transition + kTransitionTime);
    const float dur = ReadGuestF32(base, transition + kTransitionDur);
    ++g_watch.frames;
    g_watch.waited += dt;
    if (larecomp::settings::warp_transition_trace.Get())
        MC_INFO("[warper] frame {} dt {:.4f} active {} t {:.4f} / {:.4f}", g_watch.frames, dt, active ? 1 : 0,
                time, dur);
    if (active) {
        g_watch.seen_active = true;
        g_watch.last_time = time;
        g_watch.last_dt = dt;
        return;
    }

    const bool never_started = !g_watch.seen_active && g_watch.waited > std::max(dur, 0.0f) + kNeverStartedGrace;
    if (!g_watch.seen_active && !never_started) return;
    if (!larecomp::settings::warp_transition_fix.Get()) {
        if (g_watch.frames % 600 == 1)
            MC_WARN("[warper] stuck on '{}' (warp_transition_fix off)", TransitionName(base, transition));
        return;
    }
    FinishMissedWarp(ctx, base, warper, transition, never_started);
    g_watch = {};
}

// The loading wait before the flight (warper_wait.h). The offsets are what sub_8221BE98 reads.
constexpr uint32_t kWarperFirstMoveDone = 273;
constexpr uint32_t kWarperFading        = 274;
constexpr uint32_t kCineSceneReady      = 289;
constexpr uint32_t kCineGpsHold         = 292;
constexpr uint32_t kTimeScale           = 0x827D7554;
constexpr uint32_t kSaveManagerPtr      = 0x82830B10;
constexpr uint32_t kSaveNotNeeded       = 0x8286D850;
constexpr uint32_t kSaveOff             = 10096;
constexpr uint32_t kSaveRunning         = 10850;
constexpr uint32_t kSaveSucceeded       = 10851;
// The speech state 11 waits for: the manager's scenario (+2256, +2260) until its loaded byte (+467) is set.
constexpr uint32_t kSpeechPtr           = 0x8286D114;
constexpr uint32_t kSpeechScenario      = 2256;
constexpr uint32_t kSpeechScenarioId    = 2260;
constexpr uint32_t kScenarioLoaded      = 467;

// warp_wait_test
constexpr int kTestFirstMove = 1;
constexpr int kTestTimeScale = 2;
constexpr int kTestScene     = 3;

// A byte of guest memory held at 0 for one update.
struct Held {
    uint32_t address = 0;
    uint8_t before = 0;
    void Clear(uint8_t* base, uint32_t at) {
        address = at;
        before = base[at];
        base[at] = 0;
    }
    // Puts the old value back unless the update itself wrote the byte.
    void Restore(uint8_t* base) {
        if (address && base[address] == 0) base[address] = before;
    }
};

struct LoadingWait {
    mc::warper_wait::Watch watch;
    std::chrono::steady_clock::time_point last{};
    bool test_over = false;  // the way out ended the fault under test
    Held first_move, scene;
    bool time_held = false;
};
LoadingWait g_loading;
mc::warper_wait::StateLog g_state_log;

void WriteGuestF32(uint8_t* base, uint32_t addr, float value) {
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    WriteGuestU32(base, addr, bits);
}

// Before the game's update: names a loading wait that lasts, and takes the way out of one that can't end.
void BeforeUpdate(PPCContext& ctx, uint8_t* base, uint32_t warper) {
    using mc::warper_wait::WayOut;
    const auto now = std::chrono::steady_clock::now();
    // Wall clock: a wait that stops the game's own time still counts.
    const float dt = g_loading.last.time_since_epoch().count()
                         ? std::min(std::chrono::duration<float>(now - g_loading.last).count(), 1.0f)
                         : 0.0f;
    g_loading.last = now;

    mc::warper_wait::Frame f;
    f.dt = dt;
    f.state = ReadGuestU32(base, warper + kWarperState);
    const bool loading = mc::warper_wait::IsLoadingState(f.state);
    if (!loading) g_loading.test_over = false;
    const uint32_t cine = ReadGuestU32(base, kCineScriptPtr);
    const uint32_t save = ReadGuestU32(base, kSaveManagerPtr);

    const int test = loading && !g_loading.test_over ? larecomp::settings::warp_wait_test.Get() : 0;
    if (test == kTestFirstMove) g_loading.first_move.Clear(base, warper + kWarperFirstMoveDone);
    if (test == kTestTimeScale) {
        g_loading.time_held = true;
        WriteGuestF32(base, kTimeScale, 0.5f);
    }
    if (test == kTestScene && cine) g_loading.scene.Clear(base, cine + kCineSceneReady);

    f.first_move_done = base[warper + kWarperFirstMoveDone] != 0;
    f.fading = base[warper + kWarperFading] != 0;
    f.time_scale = ReadGuestF32(base, kTimeScale);
    if (cine) {
        f.scene_ready = base[cine + kCineSceneReady] != 0;
        f.gps_hold = base[cine + kCineGpsHold] != 0;
    }
    if (save) {
        f.saving = base[save + kSaveRunning] != 0;
        f.save_ok = ReadGuestU32(base, kSaveNotNeeded) || base[save + kSaveOff] || base[save + kSaveSucceeded];
    }

    if (const uint32_t speech = ReadGuestU32(base, kSpeechPtr)) {
        const uint32_t scenario = ReadGuestU32(base, speech + kSpeechScenario);
        f.speech_pending = scenario && ReadGuestU32(base, speech + kSpeechScenarioId) && !base[scenario + kScenarioLoaded];
    }
    f.paused = loading && PauseMenuOpen();

    // The same values for any warper that stays busy, in a loading state or not, paused or not.
    mc::warper_wait::State now_is;
    now_is.state = f.state;
    now_is.interlock = cine && base[cine + kCineGpsInterlock] != 0;
    if (mc::warper_wait::Busy(now_is)) {
        now_is.scene_ready = f.scene_ready;
        now_is.gps_hold = f.gps_hold;
        now_is.first_move = f.first_move_done;
        now_is.saving = f.saving;
        now_is.succeeded = save && base[save + kSaveSucceeded] != 0;
        now_is.save_off = save && base[save + kSaveOff] != 0;
        now_is.paused = PauseMenuOpen();
    }
    switch (g_state_log.Look(now_is, dt)) {
        case mc::warper_wait::StateLog::Say::kState:
            MC_INFO("[warper] busy for {:.0f} s: state {}, interlock {:d}, scene ready {:d}, GPS hold {:d}, first move {:d}, "
                    "saving {:d}, save succeeded {:d}, autosave off {:d}, pause menu {:d}",
                    g_state_log.seconds(), now_is.state, now_is.interlock, now_is.scene_ready, now_is.gps_hold,
                    now_is.first_move, now_is.saving, now_is.succeeded, now_is.save_off, now_is.paused);
            break;
        case mc::warper_wait::StateLog::Say::kOver:
            MC_INFO("[warper] no longer busy after {:.0f} s", g_state_log.seconds());
            break;
        case mc::warper_wait::StateLog::Say::kNothing: break;
    }

    const mc::warper_wait::Say say = g_loading.watch.Look(f);
    if (say.went_on)
        MC_INFO("[warper] went on after {:.1f} s of loading (state {}; it was waiting for {})", say.seconds, say.state,
                mc::warper_wait::Text(say.blocker));
    if (say.stuck)
        MC_WARN("[warper] still loading after {:.0f} s (state {}), waiting for {} ({:.0f} s on that); please send this log with "
                "your report",
                say.seconds, say.state, mc::warper_wait::Text(say.blocker), say.held);

    if (say.take == WayOut::kFinishFirstMove) {
        const uint32_t params = ReadGuestU32(base, warper + kWarperParams);
        const uint32_t transition = params ? ReadGuestU32(base, params + 108) : 0;
        MC_WARN("[warper] {:.0f} s: running the end of the camera's first move", say.held);
        g_loading.first_move = {};
        g_loading.test_over = true;
        if (transition) {
            const PPCContext saved = ctx;
            ctx.r3.u64 = warper;
            ctx.r4.u64 = ReadGuestU32(base, warper + kWarperEventId);
            ctx.r5.u64 = transition;
            __imp__rex_sub_8221B8C8(ctx, base);
            ctx = saved;
        }
        base[warper + kWarperFirstMoveDone] = 1;
    } else if (say.take == WayOut::kResetTimeScale) {
        MC_WARN("[warper] {:.0f} s: the time scale was {:.4f}; setting it to 1", say.held, f.time_scale);
        g_loading.time_held = false;
        g_loading.test_over = true;
        WriteGuestF32(base, kTimeScale, 1.0f);
    }
}

void AfterUpdate(uint8_t* base) {
    g_loading.first_move.Restore(base);
    g_loading.scene.Restore(base);
    if (g_loading.time_held) WriteGuestF32(base, kTimeScale, 1.0f);
    g_loading.first_move = g_loading.scene = {};
    g_loading.time_held = false;
}

}  // namespace

// The map left active. A race started from the tournament menu can end up with the
// pause map's exit transition (Exiting_Map_*) finished, but it and the map scene
// still enabled and active. The UI camera walk then keeps drawing the map's camera
// over the car for the whole race: the picture sits on the spot the player left
// from, with no HUD. This recovers from that state; why the game never closes the
// two is not known yet.
//
// todo: stopgap. ui_transitions.cpp fixes eased exit transitions that never end;
// whether that also covers this state (transition done, map never closed) is not
// proven. Once it is, remove this watch and ui_state_trace.cpp (with its
// CMakeLists.txt line); otherwise find why the UI state change machine
// (sub_82221DB0) never finishes the exit.
//
//   *(0x8286D814)             mcUINavMap (the GPSScene state); +0x608 the map's
//                             current transition
//   state +16                 0x20 enabled, 0x80 receives events, 0x100 active
//   state vfunc 112           deactivate (runs ondeactivate, clears 0x100)
//   state vfunc 64 (flag)     enable / disable (0x20)
//   transition +68            done
//
// Give the game a second to sort it out before doing it ourselves, through the
// same virtuals the game uses.

REX_EXTERN(__imp__rex_sub_822294C0);  // UITransition container: deactivate
REX_EXTERN(__imp__rex_sub_82229558);  // UITransition container: enable / disable
REX_EXTERN(__imp__rex_sub_82637738);  // UI state: deactivate
REX_EXTERN(__imp__rex_sub_826375B0);  // UI state: enable / disable

namespace {

constexpr uint32_t kNavMapPtr          = 0x8286D814;
constexpr uint32_t kNavMapVtable       = 0x82023AF4;
constexpr uint32_t kNavMapTransition   = 0x608;
constexpr uint32_t kTransitionDone     = 68;
constexpr uint32_t kStateEnabled       = 0x20;
constexpr uint32_t kStateActive        = 0x100;
constexpr uint32_t kVfuncEnable        = 64;
constexpr uint32_t kVfuncDeactivate    = 112;
constexpr float    kStuckMapGrace      = 1.0f;
// UI logic is *(*(kUiRootPtr) + 52); +263100 is the state change machine's phase.
constexpr uint32_t kUiRootPtr          = 0x8286D804;
constexpr uint32_t kUiLogic            = 52;
constexpr uint32_t kUiPhase            = 263100;
constexpr uint32_t kNavMapExit         = 1544;

float g_stuck_map_for = 0.0f;

bool LeftActive(uint32_t flags) {
    return (flags & (kStateEnabled | kTransitionActive | kStateActive)) == (kStateEnabled | kStateActive);
}

bool HasVirtuals(const uint8_t* base, uint32_t object, uint32_t enable, uint32_t deactivate) {
    const uint32_t vtable = ReadGuestU32(base, object);
    return vtable && ReadGuestU32(base, vtable + kVfuncEnable) == enable &&
           ReadGuestU32(base, vtable + kVfuncDeactivate) == deactivate;
}

// The map's finished exit transition, when both it and the map were left active; otherwise 0.
uint32_t StuckMapExit(const uint8_t* base, uint32_t map) {
    if (!map || ReadGuestU32(base, map) != kNavMapVtable) return 0;
    if (!LeftActive(ReadGuestU32(base, map + kTransitionFlags))) return 0;
    const uint32_t transition = ReadGuestU32(base, map + kNavMapTransition);
    if (!transition || !LeftActive(ReadGuestU32(base, transition + kTransitionFlags))) return 0;
    if (base[transition + kTransitionDone] != 1) return 0;
    if (TransitionName(base, transition).rfind("Exiting_Map_", 0) != 0) return 0;
    if (!HasVirtuals(base, map, 0x826375B0, 0x82637738)) return 0;
    if (!HasVirtuals(base, transition, 0x82229558, 0x822294C0)) return 0;
    return transition;
}

void WatchStuckMap(PPCContext& ctx, uint8_t* base, uint32_t warper, float dt) {
    if (!larecomp::settings::warp_transition_fix.Get() || ReadGuestU32(base, warper + kWarperState) != kStateIdle) {
        g_stuck_map_for = 0.0f;
        return;
    }
    const uint32_t map = ReadGuestU32(base, kNavMapPtr);
    const uint32_t transition = StuckMapExit(base, map);
    if (!transition) {
        g_stuck_map_for = 0.0f;
        return;
    }
    g_stuck_map_for += dt;
    if (g_stuck_map_for < kStuckMapGrace) return;
    g_stuck_map_for = 0.0f;

    const uint32_t root = ReadGuestU32(base, kUiRootPtr);
    const uint32_t logic = root ? ReadGuestU32(base, root + kUiLogic) : 0;
    MC_WARN("[warper] the map was left active after '{}' ({:.3f}s of {:.3f}s, map flags 0x{:X}) -- closing it",
            TransitionName(base, transition), ReadGuestF32(base, transition + kTransitionTime),
            ReadGuestF32(base, transition + kTransitionDur), ReadGuestU32(base, map + kTransitionFlags));
    MC_WARN("[warper] ui phase {}, transition {:08X}, map exit transition {:08X}",
            logic ? ReadGuestU32(base, logic + kUiPhase) : 0u, transition,
            ReadGuestU32(base, map + kNavMapExit));

    ctx.r3.u64 = transition;
    __imp__rex_sub_822294C0(ctx, base);
    ctx.r3.u64 = map;
    __imp__rex_sub_82637738(ctx, base);
    ctx.r3.u64 = transition;
    ctx.r4.u64 = 0;
    __imp__rex_sub_82229558(ctx, base);
    ctx.r3.u64 = map;
    ctx.r4.u64 = 0;
    __imp__rex_sub_826375B0(ctx, base);

    MC_INFO("[warper] map closed: map flags 0x{:X}, transition flags 0x{:X}",
            ReadGuestU32(base, map + kTransitionFlags), ReadGuestU32(base, transition + kTransitionFlags));
}

}  // namespace

// mcWarper::Update. The game's own state machine runs first; the watch looks at
// what it left behind.
extern "C" REX_FUNC(rex_sub_8221BE98) {
    const uint32_t warper = ctx.r3.u32;
    const float dt = static_cast<float>(ctx.f1.f64);
    if (warper && mc::replay_check::TakeStart()) {
        const float timer = mc::replay_check::WarpTimerAtStart(ReadGuestU32(base, warper + kWarperState), ReadGuestF32(base, warper + kWarperTimer));
        uint32_t bits;
        std::memcpy(&bits, &timer, sizeof(bits));
        WriteGuestU32(base, warper + kWarperTimer, bits);
    }
    uint32_t hidden = 0;
    if (warper && larecomp::settings::warp_transition_test_miss.Get() &&
        IsWaitState(ReadGuestU32(base, warper + kWarperState))) {
        const uint32_t transition = ReadGuestU32(base, warper + kWarperTransition);
        const uint32_t flags = transition ? ReadGuestU32(base, transition + kTransitionFlags) : 0;
        if (flags & kTransitionActive) {
            WriteGuestU32(base, transition + kTransitionFlags, flags & ~kTransitionActive);
            hidden = transition;
        }
    }
    if (warper) BeforeUpdate(ctx, base, warper);
    __imp__rex_sub_8221BE98(ctx, base);
    if (warper) AfterUpdate(base);
    if (hidden)
        WriteGuestU32(base, hidden + kTransitionFlags,
                      ReadGuestU32(base, hidden + kTransitionFlags) | kTransitionActive);
    if (warper) {
        WatchWarper(ctx, base, warper, dt);
        WatchStuckMap(ctx, base, warper, dt);
    }
}

#endif  // REXGLUE_HAS_XEO3_TARGET
