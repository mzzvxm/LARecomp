// Online races of up to 31 racers: the list of who races.
//
// How the game does it (IDB + the race scripts):
//   Who takes part is the gamer attribute ParticipantStatus. Net_NumRacers
//   (sub_82291CC0) counts them over the whole session (31) and Net_LockRacerList
//   (sub_82293770) walks the 31 players at the start of the race, gives each one
//   that takes part the attribute RacerIndex and appends it to the locked racer
//   list: 16 pointers at 0x82873E28 with their number right behind them (+64), no
//   bound. A 17th racer would be written over that number. Net_GetRacerFromList
//   (sub_82292BC0) is the only reader; the scripts use it to fill the race data
//   (race_data_extra.cpp).
//
// Here the racers past the 16th are kept in a list of their own. The number at +64
// counts all of them, as the game writes it. The start grid's places (GridIndex,
// sub_82292508) already have room for the whole session.

#include "race_data_extra.h"

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <atomic>
#include <cstring>

#include "larecomp_guest.h"

REX_EXTERN(__imp__sub_82292BC0);

namespace {

using namespace race_data_extra;

constexpr uint32_t kLockedList = 0x82873E28u;
constexpr uint32_t kLockedCount = kLockedList + 64;

std::atomic<uint32_t> g_racers[kExtraRacers];  // guest pointers of racers 16..30

uint32_t Rd32(uint32_t a) {
    uint32_t v;
    std::memcpy(&v, larecomp::guest::Membase() + a, 4);
    return __builtin_bswap32(v);
}
void Wr32(uint32_t a, uint32_t v) {
    v = __builtin_bswap32(v);
    std::memcpy(larecomp::guest::Membase() + a, &v, 4);
}

}  // namespace

// 0x82293928 (before stwx r30,r10,r28) in sub_82293770: r30 = the racer, r10 = 4 *
// its place. True: it is kept here, go on after the store (0x8229392C).
bool NetRace_82293928(PPCRegister& r30, PPCRegister& r10) {
    const uint32_t place = r10.u32 / 4;
    if (place < uint32_t(kGameRacers)) return false;
    if (place < uint32_t(kMaxRacers)) g_racers[place - kGameRacers].store(r30.u32, std::memory_order_relaxed);
    return true;
}

// Net_GetRacerFromList(place); a script native: r3 -> +0 result, +8 arguments.
extern "C" REX_FUNC(sub_82292BC0) {
    const uint32_t place = Rd32(Rd32(ctx.r3.u32 + 8));
    if (place >= uint32_t(kGameRacers) && place < uint32_t(kMaxRacers) && place < Rd32(kLockedCount)) {
        Wr32(Rd32(ctx.r3.u32), g_racers[place - kGameRacers].load(std::memory_order_relaxed));
        return;
    }
    __imp__sub_82292BC0(ctx, base);
}

#else
#include <rex/ppc/context.h>
bool NetRace_82293928(PPCRegister&, PPCRegister&) { return false; }
#endif
