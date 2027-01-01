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
// replay steered at the game's own rate would drive the car elsewhere. The record lives as long
// as the session, until the next race: a replay saved and loaded in another session has none,
// so a race driven with the keyboard can still end early there.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <cstdint>
#include <utility>
#include <atomic>
#include "settings/larecomp_settings.h"

#include "axle.h"
#include "hooks_internal.h"
#include "mc_engine/core/logging.h"
#include "replay_check.h"
#include "replay_check_rules.h"

REX_EXTERN(__imp__rex_sub_822621D8);  // the bit from the cars' positions
REX_EXTERN(__imp__rex_sub_822623E8);  // the replay manager's update: records the bit, or compares it
REX_EXTERN(__imp__rex_sub_82261E10);  // starts a recording (r4 = 0) or a replay
REX_EXTERN(__imp__rex_sub_822A8108);  // a car's matrix
REX_EXTERN(__imp__rex_sub_822B60B0);
REX_EXTERN(__imp__rex_sub_82260FB8);  // starts a recording or a replay, whole: r4 = 1 for a replay
REX_EXTERN(__imp__rex_sub_82705918);  // takes the free-roam racers off the road and picks what the race does with them  // puts the listed cars back, before a recording and before a replay

namespace {

constexpr uint32_t kReplayPtr = 0x8286EC70, kReplayFlags = 2620;
constexpr uint32_t kRecorderPtr = 0x828CCFC4, kRecorderMode = 76, kRecorderFrame = 52;
constexpr uint32_t kRacePtr = 0x8286EBF8, kRaceClockMs = 3748;
constexpr uint32_t kCarListPtr = 0x828745E4;
constexpr uint32_t kRacerManagerPtr = 0x8286D8E0;
constexpr uint32_t kStep = 0x827D7558, kTimeScale = 0x827D7554;
constexpr uint8_t kStopped = 0x04, kRecording = 0x80, kPlaying = 0x40;

// The game's update thread only.
mc::replay_check::Record g_race;
std::atomic<int> g_handling{-1};
bool g_reported = false;
// A recording was started: the record is emptied when its first update comes, not before,
// because the game also gets here on the way to showing the replay of the race just run.
bool g_new_race = false;
// For TakeStart().
bool g_started = false;
// Inside the start of a recording or of a replay.
enum class Start { kNone, kRecording, kReplay } g_start = Start::kNone;
mc::replay_check::TakenRacers g_taken_racers;
enum class Now { kNeither, kRecording, kPlaying } g_now = Now::kNeither;
// For the lines that name the car a replay first differs in: where each car was in the race's first
// update, and where the last reset found it and left it.
struct Places {
    bool known[100] = {};
    float at[100][3] = {};
    void Set(uint32_t slot, const uint32_t (&bits)[3]) {
        if (slot >= 100) return;
        known[slot] = true;
        for (int i = 0; i < 3; ++i) at[slot][i] = mc::replay_check::Float(bits[i]);
    }
};
Places g_race_start, g_reset_from, g_reset_to;

void NotePlaces(PPCContext& ctx, uint8_t* base, uint32_t list, Places& places) {
    places = {};
    const uint32_t count = ReadGuestU32(base, list + 400);
    const PPCContext saved = ctx;
    for (uint32_t i = 0; i < count && i < 100; ++i) {
        const uint32_t car = ReadGuestU32(base, list + 4 * i);
        // Only a car that is out in the world (state 1): this runs at every start, and one still being set up has no matrix to ask for.
        if (!car || ReadGuestU32(base, car + 660) != 1) continue;
        ctx.r3.u64 = car;
        __imp__rex_sub_822A8108(ctx, base);
        const uint32_t matrix = ctx.r3.u32;
        if (!matrix) continue;
        places.Set(i, {ReadGuestU32(base, matrix + 48), ReadGuestU32(base, matrix + 52), ReadGuestU32(base, matrix + 56)});
    }
    ctx = saved;
}

// Who the car is and what moved it, so that a player's log can answer it.
void NameCar(uint8_t* base, uint32_t slot) {
    const uint32_t list = ReadGuestU32(base, kCarListPtr);
    const uint32_t car = list && slot < 100 ? ReadGuestU32(base, list + 4 * slot) : 0;
    if (!car) return;
    // 50 is the player, 400 and up the city's free-roam racers, 5001 and up a race's opponents.
    MC_INFO("[replay] car {} has id {} and state {}", slot, ReadGuestU32(base, car + 140), ReadGuestU32(base, car + 660));
    if (g_race_start.known[slot])
        MC_INFO("[replay] in the race's first update car {} was at {:.1f} {:.1f} {:.1f}", slot, g_race_start.at[slot][0],
                g_race_start.at[slot][1], g_race_start.at[slot][2]);
    if (g_reset_from.known[slot] && g_reset_to.known[slot])
        MC_INFO("[replay] the reset before this replay moved car {} from {:.1f} {:.1f} {:.1f} to {:.1f} {:.1f} {:.1f}", slot,
                g_reset_from.at[slot][0], g_reset_from.at[slot][1], g_reset_from.at[slot][2], g_reset_to.at[slot][0],
                g_reset_to.at[slot][1], g_reset_to.at[slot][2]);
}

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
bool CorrectedHandling() {
    const int replay = g_handling.load(std::memory_order_relaxed);
    return replay < 0 ? !larecomp::settings::mcla_handling_stock.Get() : replay != 0;
}

void NoteQuickSteer() {
    if (g_now == Now::kRecording) g_race.NoteQuickSteer();
}
bool ReplayedQuickSteer() { return g_now == Now::kPlaying && g_race.QuickSteer(); }
bool TakeStart() { return std::exchange(g_started, false); }
}  // namespace mc::replay_check

extern "C" REX_FUNC(rex_sub_822621D8) {
    const uint32_t recorder = ReadGuestU32(base, kRecorderPtr);
    const uint8_t mode = recorder ? base[recorder + kRecorderMode] : 0;
    const bool recording = (mode & kRecording) != 0;
    if (recording) {
        if (g_new_race) {
            g_race.Clear();
            g_taken_racers.Keep();
            g_new_race = false;
        }
        auto update = Read(ctx, base);
        update.corrected_handling = !larecomp::settings::mcla_handling_stock.Get();
        g_handling = update.corrected_handling;
        if (g_race.empty()) {
            g_race_start = {};
            for (const auto& car : update.cars) g_race_start.Set(car.slot, car.pos);
        }
        g_race.Add(update);
        g_now = Now::kRecording;
    } else if (mode & kPlaying) {
        g_race.Compare(Read(ctx, base), (base[recorder + kRecorderFrame] >> 2) & 1);
        g_handling = g_race.CorrectedHandling();
        g_now = Now::kPlaying;
        if (g_race.compared() == g_race.size() && !g_race.other_race()) {
            const auto& found = g_race.found();
            MC_INFO("[replay] reached the end of its race's {} updates, {} of them with the keyboard's steering rate. Cars first differed at {}. Time first differed at {}.",
                    g_race.size(), g_race.quick_steers(), found.cars.value_or("no update"), found.time.value_or("no update"));
        }
    }
    __imp__rex_sub_822621D8(ctx, base);
    if (recording) g_race.SetBit(static_cast<uint8_t>(ctx.r3.u32 & 1));
}

extern "C" REX_FUNC(rex_sub_822623E8) {
    const uint32_t replay = ctx.r3.u32;
    const uint8_t before = base[replay + kReplayFlags];
    g_handling = -1;
    g_now = Now::kNeither;  // until this update records or compares
    // The game calls this once in every update that steps the cars, in free roam too, and never while it is paused.
    mc::axle::g_updates.fetch_add(1, std::memory_order_relaxed);
    __imp__rex_sub_822623E8(ctx, base);
    if (g_reported || (before & kStopped) || !(base[replay + kReplayFlags] & kStopped)) return;
    const uint32_t recorder = ReadGuestU32(base, kRecorderPtr);
    if (!recorder || !(base[recorder + kRecorderMode] & kPlaying)) return;
    g_reported = true;
    if (g_race.empty() || g_race.other_race()) {
        MC_WARN("[replay] stopped after {} updates: it differs from its race, and this session has no record of that race to compare", g_race.compared());
        return;
    }
    const auto& found = g_race.found();
    if (!found.cars && g_race.compared() + 2 >= g_race.size()) return;  // the end of the recording
    MC_WARN("[replay] stopped after {} of {} updates: it differs from its race. Cars first differed at {}. Time first differed at {}.",
            g_race.compared(), g_race.size(), found.cars.value_or("no update"), found.time.value_or("no update"));
    if (found.car_slot) NameCar(base, *found.car_slot);
}

extern "C" REX_FUNC(rex_sub_822B60B0) {
    const uint32_t list = ctx.r3.u32;
    const bool cars = list && list == ReadGuestU32(base, kCarListPtr);
    if (cars) NotePlaces(ctx, base, list, g_reset_from);
    __imp__rex_sub_822B60B0(ctx, base);
    if (cars) NotePlaces(ctx, base, list, g_reset_to);
}

extern "C" REX_FUNC(rex_sub_82260FB8) {
    g_start = (ctx.r4.u32 & 0xFF) ? Start::kReplay : Start::kRecording;
    __imp__rex_sub_82260FB8(ctx, base);
    g_start = Start::kNone;
}

extern "C" REX_FUNC(rex_sub_82705918) {
    const uint32_t manager = ReadGuestU32(base, kRacerManagerPtr);
    const auto word = [&](uint32_t at) { return ReadGuestU32(base, at); };
    const auto byte = [&](uint32_t at) { return base[at]; };
    if (g_start == Start::kRecording)
        g_taken_racers.Read(manager, word, byte);
    else if (g_start == Start::kReplay)
        g_taken_racers.Restore(manager, word, byte, [&](uint32_t at, uint8_t value) { base[at] = value; });
    __imp__rex_sub_82705918(ctx, base);
}

extern "C" REX_FUNC(rex_sub_82261E10) {
    if (ctx.r4.u32 & 0xFF) {
        g_handling = 0;
        g_race.Restart();
        MC_INFO("[replay] playing; this session's record has {} updates", g_race.size());
    } else {
        g_new_race = true;
    }
    g_reported = false;
    g_started = true;
    __imp__rex_sub_82261E10(ctx, base);
}

#endif  // REXGLUE_HAS_XEO3_TARGET
