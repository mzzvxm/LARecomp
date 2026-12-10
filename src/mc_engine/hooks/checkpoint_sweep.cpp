// Checkpoints and line triggers that a script asks about: "did the car cross this since I last looked".
//
// The game decides it with a swept segment. The race checkpoints are tested by sub_822653A8
// (checkpoint, end, start): a gate (a line checkpoint, +330) or a circle with a height band (+168
// radius, +180 / +184 heights) against the segment from `start` to `end`.
//  - CheckpointManager_HasHitCheckpoint (sub_82263930 -> sub_822633F0): end is the car's position
//    plus 2 m along its velocity, start is the racer's +400 (the position of the previous update).
//  - CheckpointManager_GetWhichHitCheckpoint (sub_822638F0 -> sub_82263600 -> sub_82263338, a loop
//    over the open checkpoints): end is the car's position, start is the same +400.
//  - mcTriggerLine::Check (sub_826881A8, the script's Trigger_CheckTrigger and, every update, the
//    trigger manager): the same segment, flattened, against the line.
// So the segment covers one update's travel. At 30 FPS the script runs in every update and sees every
// segment. Above 30 FPS a script thread looks only every 2nd to 4th update (see script_input.cpp), and
// the updates in between sweep a piece of road that no look ever tests: a gate or a small circle that
// the car crosses in one of those updates is never reported, however close the car was. HasHit's 2 m
// probe hides most of it (the car has to move more than 2 m between two looks); GetWhichHit's segment
// is one update long, so a gate is missed in about two looks out of three at 147 FPS.
//
// For every place in a script that asks (the running thread and its program counter, with the
// checkpoint or trigger, and the racer) it remembers where the segment ended at its previous look. A
// look that finds no hit and whose segment starts beyond that point tests the piece in between as
// well: the segment from the previous end to the new one, which contains the game's own. That is what
// the script would have been told at 30 FPS, where the previous look is the previous update. Nothing
// changes when the script looks in every update (its previous end is not behind the new start), and a
// car that jumped (a reset, a race start: more than kMaxGapM, or a previous look older than
// kWindowMs) starts afresh, so a teleport never sweeps through a gate.
//
// One place can ask for several cars. The race script (the thread and opcode of the race trace,
// 2026-11-12) asks the same checkpoint from the same opcode for the player and for every opponent in
// turn, so the checkpoint test cannot tell the cars apart by its arguments (it gets two vectors, not the
// racer). The previous ends are therefore kept per place AND per car, the car being found by where its
// segment starts: the entry of the place that ended nearest to the start (checkpoint_sweep_tracker.h).
// With one entry per place the second car found the first car's end 20 to 200 m away, no look was ever
// stretched in a race, and a gate (a line checkpoint, 46 to 161 m wide in the traced race) could still be
// missed by a car faster than the game's own probe covers: HasHit looks 2 m ahead, a script that looks
// every 33 ms (the race script's gap between looks, measured at 30 FPS and uncapped) leaves a stretch
// of speed x (33 ms - one update) - 2 m untested, i.e. above about 70 m/s at 240 FPS (77 at 144, 120 at 60). The circles of a
// race (radius 22 to 49 m in the traced race) are crossed in more than half a second even at the
// fastest car's speed and are not at risk.
//
// What is NOT at risk above 30 FPS (from the marker trace, runs mk2 and mk3): the tests that
// answer for the car's position now. The garages' scripts ask Racer_DistanceToPoint (the car's distance
// to a point) every 100 ms of game time at every frame rate (measured gap 100 to 104 ms at 30 FPS, 60 FPS
// and uncapped); the trigger manager's radius, speed and timer triggers (gas stations, sound, nitro) run
// in every update; a script that asks Trigger_CheckTrigger of a radius trigger gets the same position
// test. The looks are never further apart in real time than they are at 30 FPS (33 ms), so those cannot
// be missed by anything that does not already miss them at 30 FPS.
//
// CHECK: that the racer's +400 is the position of the previous update is read from how the three tests
// use it (every one sweeps from it to the current position) and from the trigger manager running the
// line test once per update; the code that writes it was not found. That HasHit's end is 2 m ahead
// along the car's velocity (sub_822A8148's vector, normalised, times 2.0 at 0x82040E94) is read from
// the code, not seen in a running game (the race trace's segments are the car's travel plus 2 m, which
// agrees). The hangout fix has run (8ec856d: uncapped 6 of 6 against 2 of 6); the per-car entries of a
// race have not.
//
// The bookkeeping (checkpoint_sweep_tracker.h) is checked without the game by checkpoint_sweep_test.cpp
// (how to compile it is in its first lines): the rules of one look, several cars at one place, and a simulated
// race field against a gate at 30 to 360 FPS.
//
// kWindowMs and kMaxGapM (checkpoint_sweep_tracker.h): a polling script's looks were 13 to 33 ms apart in
// the runs that measured it (script_input.cpp, MARKER3), so 100 ms is three times the longest; the
// fastest car covers about 100 m/s, i.e. 10 m in 100 ms, and 15 m leaves room for the car's own segment
// on top. A previous look older than that, or further away, is not the same drive.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>
#include <rex/kernel/title_runtime.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>

#include "checkpoint_sweep_tracker.h"
#include "hooks_internal.h"
#include "larecomp_log.h"
#include "larecomp_guest.h"

REX_EXTERN(__imp__rex_sub_822653A8);  // the recompiled checkpoint test

namespace {

// scrThread::Run (sub_82554E20) stores the thread it runs here (0 outside a script); the thread's +16
// is the program counter of the opcode being run. The same two words script_input.cpp reads.
constexpr uint32_t kCurrentScriptThread = 0x828DA3BC;
constexpr uint32_t kScriptThreadPc = 16;

using mcla::sweep::Dot;
using mcla::sweep::LookTable;
using mcla::sweep::Sub;
using mcla::sweep::V3;

V3 ReadV3(const uint8_t* base, uint32_t addr) {
    return {ReadGuestF32(base, addr), ReadGuestF32(base, addr + 4), ReadGuestF32(base, addr + 8)};
}

void WriteV3(uint8_t* base, uint32_t addr, const V3& v) {
    WriteGuestF32(base, addr, v.x);
    WriteGuestF32(base, addr + 4, v.y);
    WriteGuestF32(base, addr + 8, v.z);
}

std::mutex g_mutex;
LookTable g_looks;
std::atomic<int> g_told[2];  // checkpoint, line trigger: outcomes changed or segments extended

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

// This place's previous look of the car that is asked about, if it is recent and the segment [start,
// end] begins beyond it. Stores `end` as the car's new previous end either way. `gap_ms` is the time
// since the previous look (-1 if there was none).
bool PreviousEnd(uint32_t thread, uint32_t pc, uint32_t subject, uint32_t racer, const V3& start,
                 const V3& end, V3& previous, int64_t& gap_ms) {
    const int64_t now = NowMs();
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_looks.Update(thread, pc, subject, racer, start, end, now, previous, gap_ms);
}

}  // namespace

// The checkpoint test, called by the three natives above (and by the capture-the-flag natives, which
// test the same way). r3 = the checkpoint, r4 = the end of the segment, r5 = its start (16-byte
// vectors in guest memory); the answer is r3 = 0 or 1. The game's own test runs first; a look that
// finds nothing tests the piece of road since the script's previous look as well.
extern "C" REX_FUNC(rex_sub_822653A8) {
    const uint32_t checkpoint = ctx.r3.u32;
    const uint32_t end_ptr = ctx.r4.u32;
    const uint32_t start_ptr = ctx.r5.u32;
    const auto lr = ctx.lr;
    __imp__rex_sub_822653A8(ctx, base);

    const uint32_t thread = ReadGuestU32(base, kCurrentScriptThread);
    if (!thread || end_ptr < 0x10000u || start_ptr < 0x10000u) return;
    const uint32_t pc = ReadGuestU32(base, thread + kScriptThreadPc);
    const V3 start = ReadV3(base, start_ptr);
    const V3 end = ReadV3(base, end_ptr);
    V3 previous{};
    int64_t gap_ms = -1;
    const bool behind = PreviousEnd(thread, pc, checkpoint, 0, start, end, previous, gap_ms);
    if (!behind || (ctx.r3.u32 & 0xFFu) != 0) return;

    // The same test on [previous, end]. The scratch vector sits just under the caller's frame, and the
    // call runs a little lower still, so its frame does not reach it (the guest's stack below r1 is
    // free; the original does the same).
    const uint32_t sp = ctx.r1.u32;
    const uint32_t scratch = (sp - 0x80u) & ~15u;
    for (uint32_t i = 0; i < 16; ++i) base[scratch + i] = base[start_ptr + i];
    WriteV3(base, scratch, previous);
    ctx.r1.u32 = sp - 0x100u;
    ctx.lr = lr;
    ctx.r3.u64 = checkpoint;
    ctx.r4.u64 = end_ptr;
    ctx.r5.u64 = scratch;
    __imp__rex_sub_822653A8(ctx, base);
    ctx.r1.u32 = sp;
    ctx.lr = lr;
    if ((ctx.r3.u32 & 0xFFu) != 0) {
        ctx.r3.u64 = 1;
        // A rescue: the game's own segment said no (it ran first) and the road since the previous look
        // says yes. One line for each.
        LARECOMP_APP_INFO("[CheckpointSweep] checkpoint {:08X}: the car crossed it between two looks of "
                          "the script ({} ms apart, {:.1f} m): it is told it was hit",
                          checkpoint, gap_ms, std::sqrt(Dot(Sub(previous, start), Sub(previous, start))));
    } else {
        ctx.r3.u64 = 0;
    }
}

// 0x82688200 in mcTriggerLine::Check (sub_826881A8; r27 = the racer, r31 = the trigger), before the
// `beq` that follows the two vector stores: the racer's previous position is on the stack at r1 + 128
// (the segment's start) and the car's position at r1 + 144 (its end). A script's look (not the trigger
// manager's own, which runs in every update outside any script) that finds the start beyond its
// previous end starts the segment there instead, which contains the game's.
void Hook_TriggerLineSweep(const PPCRegister& r1, PPCRegister& r31, PPCRegister& r27) {
    uint8_t* const base = larecomp::guest::Membase();
    if (!base) return;
    const uint32_t thread = ReadGuestU32(base, kCurrentScriptThread);
    if (!thread) return;
    const uint32_t pc = ReadGuestU32(base, thread + kScriptThreadPc);
    const uint32_t start_ptr = r1.u32 + 128;
    const uint32_t end_ptr = r1.u32 + 144;
    const V3 start = ReadV3(base, start_ptr);
    const V3 end = ReadV3(base, end_ptr);
    V3 previous{};
    int64_t gap_ms = -1;
    if (!PreviousEnd(thread, pc, r31.u32, r27.u32, start, end, previous, gap_ms)) return;
    WriteV3(base, start_ptr, previous);
    // Not a rescue as such (the longer segment is tested once, so whether the game's own would have hit
    // is not known here) and it happens on most looks above 30 FPS, so it is only in a debug log.
    if (g_told[1].fetch_add(1) < 4) {
        LARECOMP_APP_DEBUG("[CheckpointSweep] line trigger {:08X}: the script looked {} ms after its "
                           "previous look; the line is tested from where the previous look ended "
                           "({:.1f} m before the car's last position)",
                           r31.u32, gap_ms, std::sqrt(Dot(Sub(previous, start), Sub(previous, start))));
    }
}
#endif  // REXGLUE_HAS_XEO3_TARGET
