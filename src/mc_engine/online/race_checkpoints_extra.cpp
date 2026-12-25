// The checkpoints of a race for the racers past the 16th.
//
// How the game does it (IDB): a checkpoint is 368 bytes and keeps, for each of 16
// racers by its place in the race data,
//     +0   kind (u32), +200 state (u32: 0 open, 1 closing, 2 opening, 3 closed),
//     +264 how far the opening or closing got (float).
// The scripts open and close them by racer (CheckpointManager_Activate- and
// DeactivateSingleCheckpoint, sub_82263820 and sub_82263898), with no bounds check:
// racer 16's kind is the checkpoint's position and its state is racer 0's progress.
// Only the first racer's checkpoints are drawn, the others' just answer "is it open".
//
// Here the values of racers 16..30 are kept beside the checkpoints, by the
// checkpoint's address. The small functions that write them are answered from there.
// Those that read them have a lot more to do (distance, direction, hit test), so they
// run as they are for racer 15 while its slot holds the asked racer's values.
// The tick (sub_822664F8) would finish an opening or a closing some frames later; as
// nothing draws it, it is finished at once.

#include "race_data_extra.h"

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "larecomp_guest.h"

REX_EXTERN(__imp__rex_sub_82263820);
REX_EXTERN(__imp__sub_82263898);
REX_EXTERN(__imp__sub_82266F20);
REX_EXTERN(__imp__rex_sub_822633F0);
REX_EXTERN(__imp__rex_sub_82263338);
REX_EXTERN(__imp__rex_sub_822636A0);
REX_EXTERN(__imp__rex_sub_82263780);
REX_EXTERN(__imp__rex_sub_827430D8);
REX_EXTERN(__imp__rex_sub_82266208);
REX_EXTERN(__imp__rex_sub_82265240);
REX_EXTERN(__imp__rex_sub_82264C90);
REX_EXTERN(__imp__rex_sub_82251338);

namespace {

using namespace race_data_extra;

constexpr uint32_t kCheckpointSize = 368;
constexpr uint32_t kKind = 0, kState = 200, kProgress = 264;
constexpr uint32_t kOpen = 0, kClosing = 1, kOpening = 2, kClosed = 3;
constexpr uint32_t kManager = 0x8286ECB0u;  // the checkpoint manager; +32 = its list
constexpr uint32_t kManagerList = 32;
constexpr uint32_t kListItems = 4, kListCount = 8;  // u32 first checkpoint, u16 how many
constexpr uint32_t kRaceObject = 0x8286EBF8u;       // +4 = the list of the race
constexpr int kBorrowed = kGameRacers - 1;

struct Slot {
    uint32_t kind = 0, state = kClosed;
};
using Slots = std::array<Slot, kExtraRacers>;

std::mutex g_mutex;
std::unordered_map<uint32_t, Slots> g_checkpoints;  // under g_mutex
std::atomic<bool> g_any{false};

uint8_t* Base() { return larecomp::guest::Membase(); }
uint32_t Rd32(uint32_t a) {
    uint32_t v;
    std::memcpy(&v, Base() + a, 4);
    return __builtin_bswap32(v);
}
uint32_t Rd16(uint32_t a) { return (uint32_t(Base()[a]) << 8) | Base()[a + 1]; }
void Wr32(uint32_t a, uint32_t v) {
    v = __builtin_bswap32(v);
    std::memcpy(Base() + a, &v, 4);
}

bool IsExtra(int32_t racer) { return racer >= kGameRacers && racer < kMaxRacers; }

Slot Get(uint32_t checkpoint, int32_t racer) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto it = g_checkpoints.find(checkpoint);
    return it == g_checkpoints.end() ? Slot{} : it->second[size_t(racer - kGameRacers)];
}

void Set(uint32_t checkpoint, int32_t racer, const Slot& slot) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_checkpoints[checkpoint][size_t(racer - kGameRacers)] = slot;
    g_any.store(true, std::memory_order_relaxed);
}

void Forget(uint32_t checkpoint) {
    if (!g_any.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    g_checkpoints.erase(checkpoint);
    if (g_checkpoints.empty()) g_any.store(false, std::memory_order_relaxed);
}

void Copy(uint32_t to, uint32_t from) {
    if (!g_any.load(std::memory_order_relaxed) || to == from) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    const auto it = g_checkpoints.find(from);
    if (it == g_checkpoints.end()) {
        g_checkpoints.erase(to);
    } else {
        const Slots slots = it->second;  // the insertion can move the table
        g_checkpoints[to] = slots;
    }
}

// The checkpoint a script names by its number in the manager's list.
uint32_t CheckpointAt(uint32_t number) {
    const uint32_t manager = Rd32(kManager);
    const uint32_t list = manager ? Rd32(manager + kManagerList) : 0;
    if (!list || number >= Rd16(list + kListCount)) return 0;
    return Rd32(list + kListItems) + number * kCheckpointSize;
}

// Racer 15's slot of every checkpoint of a list, holding another racer's values
// until the end of the scope.
class Borrow {
public:
    Borrow(uint32_t list, int32_t racer) {
        if (!list) return;
        first_ = Rd32(list + kListItems);
        const uint32_t count = first_ ? Rd16(list + kListCount) : 0;
        saved_.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t c = first_ + i * kCheckpointSize;
            const Slot slot = Get(c, racer);
            saved_.push_back({Rd32(c + kKind + 4 * kBorrowed), Rd32(c + kState + 4 * kBorrowed)});
            Wr32(c + kKind + 4 * kBorrowed, slot.kind);
            Wr32(c + kState + 4 * kBorrowed, slot.state);
        }
    }
    ~Borrow() {
        for (size_t i = 0; i < saved_.size(); ++i) {
            const uint32_t c = first_ + uint32_t(i) * kCheckpointSize;
            Wr32(c + kKind + 4 * kBorrowed, saved_[i].kind);
            Wr32(c + kState + 4 * kBorrowed, saved_[i].state);
        }
    }
    Borrow(const Borrow&) = delete;
    Borrow& operator=(const Borrow&) = delete;

private:
    uint32_t first_ = 0;
    std::vector<Slot> saved_;
};

}  // namespace

// CheckpointManager_ActivateSingleCheckpoint(racer, checkpoint, kind); a script
// native: r3 -> +0 result, +8 arguments.
extern "C" REX_FUNC(rex_sub_82263820) {
    const uint32_t args = Rd32(ctx.r3.u32 + 8);
    const int32_t racer = int32_t(Rd32(args));
    if (racer < kGameRacers) return __imp__rex_sub_82263820(ctx, base);
    const uint32_t checkpoint = CheckpointAt(Rd32(args + 4));
    if (checkpoint && IsExtra(racer)) Set(checkpoint, racer, {Rd32(args + 8), kOpen});
}

// CheckpointManager_DeactivateSingleCheckpoint(racer, checkpoint).
extern "C" REX_FUNC(sub_82263898) {
    const uint32_t args = Rd32(ctx.r3.u32 + 8);
    const int32_t racer = int32_t(Rd32(args));
    if (racer < kGameRacers) return __imp__sub_82263898(ctx, base);
    const uint32_t checkpoint = CheckpointAt(Rd32(args + 4));
    if (checkpoint && IsExtra(racer)) Set(checkpoint, racer, {Get(checkpoint, racer).kind, kClosed});
}

// Is (checkpoint pointer, racer) open?
extern "C" REX_FUNC(sub_82266F20) {
    const uint32_t args = Rd32(ctx.r3.u32 + 8);
    const int32_t racer = int32_t(Rd32(args + 4));
    if (racer < kGameRacers) return __imp__sub_82266F20(ctx, base);
    const uint32_t checkpoint = Rd32(args);
    Wr32(Rd32(ctx.r3.u32), checkpoint && IsExtra(racer) && Get(checkpoint, racer).state == kOpen);
}

// Did a car hit this checkpoint: (manager, car, racer, checkpoint).
extern "C" REX_FUNC(rex_sub_822633F0) {
    if (ctx.r5.s32 < kGameRacers) return __imp__rex_sub_822633F0(ctx, base);
    const Borrow borrow(Rd32(ctx.r3.u32 + kManagerList), IsExtra(ctx.r5.s32) ? ctx.r5.s32 : kMaxRacers - 1);
    ctx.r5.u64 = kBorrowed;
    __imp__rex_sub_822633F0(ctx, base);
}

// Which checkpoint did it hit: (manager, racer, from, to).
extern "C" REX_FUNC(rex_sub_82263338) {
    if (ctx.r4.s32 < kGameRacers) return __imp__rex_sub_82263338(ctx, base);
    const Borrow borrow(Rd32(ctx.r3.u32 + kManagerList), IsExtra(ctx.r4.s32) ? ctx.r4.s32 : kMaxRacers - 1);
    ctx.r4.u64 = kBorrowed;
    __imp__rex_sub_82263338(ctx, base);
}

// The open checkpoint closest to a car: (result, list, car, racer).
extern "C" REX_FUNC(rex_sub_822636A0) {
    if (ctx.r6.s32 < kGameRacers) return __imp__rex_sub_822636A0(ctx, base);
    const Borrow borrow(ctx.r4.u32, IsExtra(ctx.r6.s32) ? ctx.r6.s32 : kMaxRacers - 1);
    ctx.r6.u64 = kBorrowed;
    __imp__rex_sub_822636A0(ctx, base);
}

// How far the closest open one is: (list, racer, position).
extern "C" REX_FUNC(rex_sub_82263780) {
    if (ctx.r4.s32 < kGameRacers) return __imp__rex_sub_82263780(ctx, base);
    const Borrow borrow(ctx.r3.u32, IsExtra(ctx.r4.s32) ? ctx.r4.s32 : kMaxRacers - 1);
    ctx.r4.u64 = kBorrowed;
    __imp__rex_sub_82263780(ctx, base);
}

// How far a racer still has to go: (this, racer). It also reads the racer's entry of
// the race data, so it starts with the real number and RaceCheckpoint_82743110 hands
// it the borrowed one.
extern "C" REX_FUNC(rex_sub_827430D8) {
    const uint32_t race = Rd32(kRaceObject);
    if (!IsExtra(ctx.r4.s32) || race == 0) return __imp__rex_sub_827430D8(ctx, base);
    const Borrow borrow(Rd32(race + 4), ctx.r4.s32);
    __imp__rex_sub_827430D8(ctx, base);
}

// 0x82743110 in sub_827430D8 (before lwz r31,32(r30)): r30 = the racer's entry of
// the race data, r27 = the racer, from here on only used for its checkpoints.
void RaceCheckpoint_82743110(PPCRegister& r27) {
    if (IsExtra(r27.s32)) r27.u64 = kBorrowed;
}

// A checkpoint's constructor, destructor and copies (to, from).
extern "C" REX_FUNC(rex_sub_82266208) {
    Forget(ctx.r3.u32);
    __imp__rex_sub_82266208(ctx, base);
}
extern "C" REX_FUNC(rex_sub_82265240) {
    Forget(ctx.r3.u32);
    __imp__rex_sub_82265240(ctx, base);
}
extern "C" REX_FUNC(rex_sub_82264C90) {
    Copy(ctx.r3.u32, ctx.r4.u32);
    __imp__rex_sub_82264C90(ctx, base);
}
extern "C" REX_FUNC(rex_sub_82251338) {
    Copy(ctx.r3.u32, ctx.r4.u32);
    __imp__rex_sub_82251338(ctx, base);
}

#else
#include <rex/ppc/context.h>
void RaceCheckpoint_82743110(PPCRegister&) {}
#endif
