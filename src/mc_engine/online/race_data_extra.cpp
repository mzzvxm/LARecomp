// Racers 17..31 of a race, next to the game's own 16.
//
// How the game describes a race (IDB + the race scripts):
//   RaceData is a struct the scripts and the native code share byte for byte:
//     +0    race index
//     +4    script array header, the number of entries (16)
//     +8    16 entries of 192 bytes
//     +3080 number of racers, then the race's settings up to +3180
//   and an entry holds
//     +0 racer, +8 kind (0 this player, 1 another player, 2 the game's), +16 HUD
//     element, +24 checkpoint, +28 lap, +32 finish time,
//     +36  script array of 15: how long each lap took
//     +100 script array of 15: when each lap started
//     +164 rank, +168 colour, +172..+188 statistics.
//   NetworkCore fills one in its own stack, hands it to the race's script and to
//   the native race object (at +8 of it), and that script hands it to the script
//   that runs the race. 725 call sites push the whole struct by its size, so it
//   cannot grow.
//
// Here entries 16..30 live in a block of their own, one block per RaceData,
// found by the RaceData's address. Nothing in the game's layout moves:
//   - the script VM's array instruction (sub_82554E20 @0x825561EC) gives the
//     block's entry for an index past 15, where the game stops the script with
//     "Array overrun";
//   - the VM's pointer check (sub_82553A88), which knows a thread's own stack and
//     the globals only, also accepts the blocks;
//   - every copy of a RaceData copies its block: the native copy sub_82255E68 and
//     the arguments of a new script (sub_82554800);
//   - the native code that walks or indexes the entries has one hook where it has
//     just computed an entry's address (the RaceEntry_ hooks in
//     larecomp_config.toml).
// A race of 16 or fewer never makes a block, and without one every hook here
// leaves the game's registers alone.
//
// Last Man Out has one lap fewer than it has racers, so with 17 or more it has
// more laps than the 15 an entry keeps. The two lap arrays are only read for the
// lap being driven, so the laps past the last slot share it.

#include "race_data_extra.h"

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

#include "larecomp_guest.h"
#include "larecomp_log.h"

REX_EXTERN(__imp__rex_sub_82553A88);
REX_EXTERN(__imp__rex_sub_82554800);
REX_EXTERN(__imp__rex_sub_82255E68);
REX_EXTERN(__imp__rex_sub_82250310);
REX_EXTERN(__imp__rex_sub_822565D8);
REX_EXTERN(__imp__sub_823BEB70);

namespace {

using namespace race_data_extra;

constexpr uint32_t kHeader = 4;           // the entries' script array, in a RaceData
constexpr uint32_t kEntries = 8;
constexpr uint32_t kCount = 3080;
constexpr uint32_t kGameEntries = kGameRacers * kEntrySize;
constexpr uint32_t kRaceDataSize = 3180;
constexpr uint32_t kEntryKind = 8, kEntryLapTime = 36, kEntryLapStart = 100;
constexpr uint32_t kRaceObjectData = 8;   // the RaceData in the native race object

constexpr uint32_t kThreadStackSize = 64, kThreadStack = 80;  // script thread, size in dwords
constexpr uint32_t kThreadFirstArgument = 92;                 // in dwords from the stack's start

constexpr uint32_t kBlocksPerChunk = 16;
constexpr size_t kMaxBlocks = 256;

struct Block {
    uint32_t race_data = 0;  // 0 = free
    uint32_t extra = 0;      // guest address of the 15 entries
};

std::mutex g_mutex;
std::vector<Block> g_blocks;              // under g_mutex
std::atomic<uint32_t> g_in_use{0};
std::atomic<uint32_t> g_low{0xFFFFFFFFu}, g_high{0};  // guest range of all blocks

uint8_t* Base() { return larecomp::guest::Membase(); }
uint32_t Rd32(uint32_t a) {
    uint32_t v;
    std::memcpy(&v, Base() + a, 4);
    return __builtin_bswap32(v);
}
void Wr32(uint32_t a, uint32_t v) {
    v = __builtin_bswap32(v);
    std::memcpy(Base() + a, &v, 4);
}

// What the game's constructor sub_82250310 gives an entry.
void SetDefaults(uint32_t extra) {
    std::memset(Base() + extra, 0, kExtraSize);
    for (int i = 0; i < kExtraRacers; ++i) {
        const uint32_t e = extra + uint32_t(i) * kEntrySize;
        Wr32(e + kEntryKind, 2);
        Wr32(e + kEntryLapTime, kLapSlots);
        Wr32(e + kEntryLapStart, kLapSlots);
    }
}

Block* Find(uint32_t race_data) {
    for (Block& b : g_blocks)
        if (b.race_data == race_data) return &b;
    return nullptr;
}

Block* Create(uint32_t race_data) {
    Block* free_block = Find(0);
    if (!free_block && g_blocks.size() < kMaxBlocks) {
        auto* memory = larecomp::guest::AddressSpace();
        const uint32_t size = kBlocksPerChunk * kExtraSize;
        const uint32_t chunk = memory ? memory->SystemHeapAlloc(size, 0x1000) : 0;
        if (chunk) {
            const size_t first = g_blocks.size();
            for (uint32_t i = 0; i < kBlocksPerChunk; ++i) g_blocks.push_back({0, chunk + i * kExtraSize});
            if (chunk < g_low.load()) g_low.store(chunk);
            if (chunk + size > g_high.load()) g_high.store(chunk + size);
            free_block = &g_blocks[first];
        }
    }
    if (!free_block) {
        LARECOMP_APP_ERROR("[race-data] no room for the racers past 16");
        return nullptr;
    }
    free_block->race_data = race_data;
    g_in_use.fetch_add(1);
    SetDefaults(free_block->extra);
    return free_block;
}

void Release(Block& b) {
    b.race_data = 0;
    g_in_use.fetch_sub(1);
}

// The 15 entries of a RaceData, 0 if it has none.
uint32_t ExtraOf(uint32_t race_data) {
    if (g_in_use.load(std::memory_order_relaxed) == 0) return 0;
    std::lock_guard<std::mutex> lock(g_mutex);
    const Block* b = Find(race_data);
    return b ? b->extra : 0;
}

void CopyExtra(uint32_t to, uint32_t from) {
    if (g_in_use.load(std::memory_order_relaxed) == 0) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    const Block* source = Find(from);
    if (source) {
        const uint32_t extra = source->extra;  // Create may move the list
        Block* target = Find(to);
        if (!target) target = Create(to);
        if (target) std::memmove(Base() + target->extra, Base() + extra, kExtraSize);
    } else if (Block* target = Find(to)) {
        Release(*target);
    }
}

void ReleaseRange(uint32_t from, uint32_t size) {
    for (Block& b : g_blocks)
        if (b.race_data != 0 && b.race_data - from < size) Release(b);
}

// An entry's address by its place: `reg` was computed as race_data + 192 * i +
// `offset`. For i past 15 it becomes the same field of the extra entry.
void Redirect(PPCRegister& reg, uint32_t race_data, uint32_t distance) {
    const int32_t index = int32_t(distance) / int32_t(kEntrySize);
    if (index < kGameRacers || index >= kMaxRacers) return;
    const uint32_t extra = ExtraOf(race_data);
    if (extra) reg.u64 = reg.u32 - race_data - kEntries - kGameEntries + extra;
}

}  // namespace

namespace race_data_extra {

uint32_t Entry(uint32_t race_data, int index) {
    if (race_data == 0 || index < 0 || index >= kMaxRacers) return 0;
    if (index < kGameRacers) return race_data + kEntries + uint32_t(index) * kEntrySize;
    const uint32_t extra = ExtraOf(race_data);
    return extra ? extra + uint32_t(index - kGameRacers) * kEntrySize : 0;
}

}  // namespace race_data_extra

// The script VM's array instruction, sub_82554E20 @0x825561EC (before bge to
// "Array overrun"): r5 = the array's size, r6 = dwords per element, r7 = the
// array, r10 = the index, r8 = byte offset of the result in the stack r11. True:
// the result is stored and the instruction is done (0x82556210).
bool RaceData_ScriptArray(PPCRegister& r5, PPCRegister& r6, PPCRegister& r7, PPCRegister& r10,
                          PPCRegister& r8, PPCRegister& r11) {
    if (r10.s32 < r5.s32) return false;
    if (r5.s32 == kGameRacers && r6.s32 == int(kEntrySize / 4) && r10.s32 < kMaxRacers) {
        const uint32_t race_data = r7.u32 - kHeader;
        uint32_t extra = 0;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            const Block* b = Find(race_data);
            if (!b) b = Create(race_data);
            if (b) extra = b->extra;
        }
        if (!extra) return false;
        Wr32(r11.u32 + r8.u32, extra + uint32_t(r10.s32 - kGameRacers) * kEntrySize);
        return true;
    }
    // A lap array of an entry: +36 or +100 with 15 behind both headers.
    if (r5.s32 == kLapSlots && r6.s32 == 1 && r10.s32 < kMaxRacers) {
        const uint32_t other = kEntryLapStart - kEntryLapTime;
        if (Rd32(r7.u32 + other) != uint32_t(kLapSlots) && Rd32(r7.u32 - other) != uint32_t(kLapSlots))
            return false;
        Wr32(r11.u32 + r8.u32, r7.u32 + 4 * uint32_t(kLapSlots));
        return true;
    }
    return false;
}

// (thread, pointer) -> may a script read or write there?
extern "C" REX_FUNC(rex_sub_82553A88) {
    const uint32_t pointer = ctx.r4.u32;
    if (pointer >= g_low.load(std::memory_order_relaxed) && pointer < g_high.load(std::memory_order_relaxed)) {
        ctx.r3.u64 = 1;
        return;
    }
    __imp__rex_sub_82553A88(ctx, base);
}

// Starts a script thread: (thread, program or 0, arguments, their size). The
// arguments go to the end of the script's statics at the bottom of its stack,
// and the stack was another script's before.
extern "C" REX_FUNC(rex_sub_82554800) {
    const uint32_t thread = ctx.r3.u32, arguments = ctx.r5.u32, size = ctx.r6.u32;
    __imp__rex_sub_82554800(ctx, base);
    if (g_in_use.load(std::memory_order_relaxed) == 0) return;
    const uint32_t stack = Rd32(thread + kThreadStack);
    if (!stack) return;
    std::vector<uint32_t> copied;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        ReleaseRange(stack, Rd32(thread + kThreadStackSize) * 4);
        if (size >= kRaceDataSize)
            for (const Block& b : g_blocks)
                if (b.race_data != 0 && b.race_data - arguments <= size - kRaceDataSize) copied.push_back(b.race_data);
    }
    const uint32_t target = stack + 4 * Rd32(thread + kThreadFirstArgument);
    for (uint32_t race_data : copied) CopyExtra(target + (race_data - arguments), race_data);
}

// RaceData copy: (to, from).
extern "C" REX_FUNC(rex_sub_82255E68) {
    const uint32_t to = ctx.r3.u32, from = ctx.r4.u32;
    __imp__rex_sub_82255E68(ctx, base);
    CopyExtra(to, from);
}

// RaceData constructor.
extern "C" REX_FUNC(rex_sub_82250310) {
    const uint32_t race_data = ctx.r3.u32;
    __imp__rex_sub_82250310(ctx, base);
    if (g_in_use.load(std::memory_order_relaxed) == 0) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (Block* b = Find(race_data)) Release(*b);
}

// Destructor of the native race object.
extern "C" REX_FUNC(rex_sub_822565D8) {
    const uint32_t race_data = ctx.r3.u32 + kRaceObjectData;
    __imp__rex_sub_822565D8(ctx, base);
    if (g_in_use.load(std::memory_order_relaxed) == 0) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    if (Block* b = Find(race_data)) Release(*b);
}

// A loop over the entries, after its `addi reg,reg,192`: a pointer that has just
// left the 16th entry goes on at the first extra one, at the same field.
void RaceEntry_Step(PPCRegister& reg) {
    if (g_in_use.load(std::memory_order_relaxed) == 0) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    for (const Block& b : g_blocks) {
        if (b.race_data == 0) continue;
        const uint32_t field = reg.u32 - (b.race_data + kEntries + kGameEntries);
        if (field < kEntrySize) {
            reg.u64 = b.extra + field;
            return;
        }
    }
}

// After `reg = race_data + 192 * index`.
void RaceEntry_ByRaceData(PPCRegister& reg, PPCRegister& race_data) {
    if (g_in_use.load(std::memory_order_relaxed) == 0) return;
    Redirect(reg, race_data.u32, reg.u32 - race_data.u32);
}
void RaceEntry_ByIndex(PPCRegister& reg, PPCRegister& index) {
    if (g_in_use.load(std::memory_order_relaxed) == 0) return;
    Redirect(reg, reg.u32 - kEntrySize * index.u32, kEntrySize * index.u32);
}

// sub_82743E28 lists the human racers in its stack frame, with room for 18, before
// it sets how hard the game's own racers drive. After each `addi reg,r1,80`: the list
// is here instead.
void RaceEntry_HumanList(PPCRegister& reg) {
    static const uint32_t list = [] {
        auto* memory = larecomp::guest::AddressSpace();
        return memory ? memory->SystemHeapAlloc(4 * kMaxRacers, 0x10) : 0u;
    }();
    if (list) reg.u64 = list;
}

// CineScript_Cars_AssignIdToSlot(racer uid, slot): the race scripts give the scene
// before the race every racer, and it has 16 slots in front of its own fields. The
// scenes name cars of the first slots only.
extern "C" REX_FUNC(sub_823BEB70) {
    if (Rd32(Rd32(ctx.r3.u32 + 8) + 4) < uint32_t(kGameRacers)) __imp__sub_823BEB70(ctx, base);
}

// 0x8229C794 (after li r28,8) in sub_8229C750, the ranks at the end of a race: r28 =
// the rank of the first eliminated racer, the next ones count down from it; r29 = the
// race data. With more than 8 racers they would reach 0, which leaves no rank.
void RaceEntry_EliminatedRank(PPCRegister& r28, PPCRegister& r29) {
    const int32_t racers = int32_t(Rd32(r29.u32 + kCount));
    if (racers > r28.s32 && racers <= kMaxRacers) r28.u64 = uint64_t(racers);
}

#else
#include <rex/ppc/context.h>
namespace race_data_extra {
uint32_t Entry(uint32_t race_data, int index) {
    return index < 0 || index >= kGameRacers ? 0 : race_data + 8 + uint32_t(index) * kEntrySize;
}
}  // namespace race_data_extra
bool RaceData_ScriptArray(PPCRegister&, PPCRegister&, PPCRegister&, PPCRegister&, PPCRegister&, PPCRegister&) {
    return false;
}
void RaceEntry_Step(PPCRegister&) {}
void RaceEntry_HumanList(PPCRegister&) {}
void RaceEntry_EliminatedRank(PPCRegister&, PPCRegister&) {}
void RaceEntry_ByRaceData(PPCRegister&, PPCRegister&) {}
void RaceEntry_ByIndex(PPCRegister&, PPCRegister&) {}
#endif
