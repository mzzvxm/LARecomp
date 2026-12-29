// The ranks at the end of an online race: only for players who have a place in it.
//
// How the game does it:
//   sub_8229C750 walks the 31 players of the session and writes each one's rank into the race's entry number
//   RacerIndex (192 bytes each, rank at +164), then reads it back for the results. A player who is not in the race has
//   RacerIndex -1 (Net_LockRacerList sub_82293770 @0x82293930), and nobody looks: with a rank or a "left the race"
//   status left in its attributes, the rank goes 192 bytes before the first entry, outside the race data, and the
//   "left the race" path writes -1 over the size of the entries' script array.
//
// Here both loops go on to the next player when this one has no entry, the way they do for an empty place.
#ifndef REXGLUE_HAS_XEO3_TARGET
#include <atomic>
#include <cstdint>
#include <cstring>

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "race_ranks.h"

REX_EXTERN(rex_sub_822051A0);  // signed gamer attribute

namespace {

constexpr uint32_t kAttrRacerIndex = 7;
constexpr uint32_t kRacerCount = 3080;  // in the race data
constexpr int32_t kEntries = 16;        // the race data always has these

std::atomic<bool> g_logged{false};

}  // namespace

// 0x8229C7CC and 0x8229C96C in sub_8229C750: r31 = the player, r29 = the race data. True: it has no entry, go on to the
// next player.
bool RaceRanks_NoEntry(PPCRegister& r31, PPCRegister& r29) {
    const uint32_t player = r31.u32;
    const uint32_t race_data = r29.u32;
    const uint8_t* base = larecomp::guest::Membase();
    if (!base || !race_data) return false;
    uint32_t racers;
    std::memcpy(&racers, base + race_data + kRacerCount, sizeof(racers));
    racers = __builtin_bswap32(racers);
    const int32_t index = int32_t(larecomp::guest::Call<uint32_t>(rex_sub_822051A0, player, kAttrRacerIndex));
    auto occupied = [&](int32_t slot) {
        uint32_t racer;
        std::memcpy(&racer, base + race_data + 8 + 192 * slot, sizeof(racer));
        return racer != 0;
    };
    if (larecomp::race_ranks::HasRacer(index, racers, kEntries, occupied)) return false;
    if (!g_logged.exchange(true, std::memory_order_relaxed))
        LARECOMP_APP_INFO("[online] race over: a player with no place in the race (index {}) gets no rank", index);
    return true;
}

#else
#include <rex/ppc/context.h>
bool RaceRanks_NoEntry(PPCRegister&, PPCRegister&) { return false; }
#endif
