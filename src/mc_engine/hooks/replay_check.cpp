// Where a replay stops matching its race.
//
// A replay stores the player's controls and each update's step, and the game simulates everything
// else again. Every update (sub_822621D8) it takes one bit from the positions of the cars and
// compares it with the race's; at the first mismatch it sets 0x04 in the replay manager's flags
// and the replay ends. That says nothing about why, so the race's updates are kept here and the
// log names the first values that differed.
//
// The same record holds what the replay must repeat and the game's own recording does not: the
// keyboard's quick steering rate (keyboard_native.cpp) depends on keys held in the race, and a
// replay steered at the game's own rate would drive the car elsewhere. A saved replay loaded
// later has no record, so a race driven with the keyboard can still end early there.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <cstdint>

#include "hooks_internal.h"
#include "mc_engine/core/logging.h"
#include "replay_check.h"
#include "replay_check_rules.h"

REX_EXTERN(__imp__rex_sub_822621D8);  // the bit from the cars' positions
REX_EXTERN(__imp__rex_sub_822623E8);  // the replay manager's update: records the bit, or compares it
REX_EXTERN(__imp__rex_sub_82261E10);  // starts a recording (r4 = 0) or a replay
REX_EXTERN(__imp__rex_sub_82261BF8);  // loads a saved replay (r4 != 0)
REX_EXTERN(__imp__rex_sub_822A8108);  // a car's matrix

namespace {

constexpr uint32_t kReplayPtr = 0x8286EC70, kReplayFlags = 2620;
constexpr uint32_t kRecorderPtr = 0x828CCFC4, kRecorderMode = 76, kRecorderFrame = 52;
constexpr uint32_t kRacePtr = 0x8286EBF8, kRaceClockMs = 3748;
constexpr uint32_t kCarListPtr = 0x828745E4;
constexpr uint32_t kStep = 0x827D7558, kTimeScale = 0x827D7554;
constexpr uint8_t kStopped = 0x04, kRecording = 0x80, kPlaying = 0x40;

// The game's update thread only.
mc::replay_check::Record g_race;
bool g_reported = false;
enum class Now { kNeither, kRecording, kPlaying } g_now = Now::kNeither;

// The cars sub_822621D8 takes its bit from, with their positions.
mc::replay_check::Update Read(PPCContext& ctx, uint8_t* base) {
    mc::replay_check::Update update;
    update.step = ReadGuestU32(base, kStep);
    update.scale = ReadGuestU32(base, kTimeScale);
    const uint32_t race = ReadGuestU32(base, kRacePtr);
    update.race_ms = race ? static_cast<int32_t>(ReadGuestU32(base, race + kRaceClockMs)) : 0;

    const uint32_t list = ReadGuestU32(base, kCarListPtr);
    if (!list) return update;
    const bool second = base[ReadGuestU32(base, ctx.r13.u32) + 72] != 0;
    const uint32_t count = ReadGuestU32(base, list + (second ? 804 : 400));
    const PPCContext saved = ctx;
    for (uint32_t i = 0; i < count && i < 100; ++i) {
        const uint32_t car = ReadGuestU32(base, list + (second ? 404 : 0) + 4 * i);
        if (!car) continue;
        if (ReadGuestU32(base, car + 660) != 1) {
            ctx.r3.u64 = car;
            rex::ppc::ResolveFunction(ReadGuestU32(base, ReadGuestU32(base, car) + 40))(ctx, base);
            if (!(ctx.r3.u32 & 0xFF)) continue;
        }
        ctx.r3.u64 = car;
        __imp__rex_sub_822A8108(ctx, base);
        const uint32_t matrix = ctx.r3.u32;
        update.cars.push_back({i, {ReadGuestU32(base, matrix + 48), ReadGuestU32(base, matrix + 52), ReadGuestU32(base, matrix + 56)}});
    }
    ctx = saved;
    return update;
}

}  // namespace

namespace mc::replay_check {
void NoteQuickSteer() {
    if (g_now == Now::kRecording) g_race.NoteQuickSteer();
}
bool ReplayedQuickSteer() { return g_now == Now::kPlaying && g_race.QuickSteer(); }
}  // namespace mc::replay_check

extern "C" REX_FUNC(rex_sub_822621D8) {
    const uint32_t recorder = ReadGuestU32(base, kRecorderPtr);
    const uint8_t mode = recorder ? base[recorder + kRecorderMode] : 0;
    if (mode & kRecording) {
        g_race.Add(Read(ctx, base));
        g_now = Now::kRecording;
    } else if (mode & kPlaying) {
        g_race.Compare(Read(ctx, base));
        g_now = Now::kPlaying;
    }
    __imp__rex_sub_822621D8(ctx, base);
}

extern "C" REX_FUNC(rex_sub_822623E8) {
    const uint32_t replay = ctx.r3.u32;
    const uint8_t before = base[replay + kReplayFlags];
    g_now = Now::kNeither;  // until this update records or compares
    __imp__rex_sub_822623E8(ctx, base);
    if (g_reported || (before & kStopped) || !(base[replay + kReplayFlags] & kStopped)) return;
    const uint32_t recorder = ReadGuestU32(base, kRecorderPtr);
    if (!recorder || !(base[recorder + kRecorderMode] & kPlaying)) return;
    g_reported = true;
    if (g_race.empty()) {
        MC_WARN("[replay] stopped after {} updates: it differs from its race, and this session has no record of that race to compare", g_race.compared());
        return;
    }
    const auto& found = g_race.found();
    if (!found.cars && g_race.compared() + 2 >= g_race.size()) {
        MC_INFO("[replay] played to its end ({} updates)", g_race.compared());
        return;
    }
    MC_WARN("[replay] stopped after {} of {} updates: it differs from its race. Cars first differed at {}. Time first differed at {}.",
            g_race.compared(), g_race.size(), found.cars.value_or("no update"), found.time.value_or("no update"));
}

extern "C" REX_FUNC(rex_sub_82261E10) {
    if (ctx.r4.u32 & 0xFF) {
        g_race.Restart();
        MC_INFO("[replay] playing a race of {} updates", g_race.size());
    } else {
        g_race.Clear();
    }
    g_reported = false;
    __imp__rex_sub_82261E10(ctx, base);
}

extern "C" REX_FUNC(rex_sub_82261BF8) {
    // A saved replay is another race than the one kept here.
    if (ctx.r4.u32 & 0xFF) g_race.Clear();
    __imp__rex_sub_82261BF8(ctx, base);
}

#endif  // REXGLUE_HAS_XEO3_TARGET
