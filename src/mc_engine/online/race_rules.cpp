// What the host of an online room allows in its races: two wheels, hydraulics, shifting for the boost.
//
// Create Match has a row for each (the game's own on/off row). The room the game opens by itself gets the defaults
// (race_rules_core.h). The rules hold for the player's own car, from the grid to the finish, and travel with the race
// options, which every player gets from the host; free roam and everything offline are as the game made them.
//
//   sub_8226BAD0  creates the session
//   sub_82295BC8  (attributes, id, block): the host writes a block attribute; 18 is the race options
//   sub_8227D1B0  (to, block): a player takes the race options over
//
#include "race_rules_core.h"

#ifndef REXGLUE_HAS_XEO3_TARGET

#include <atomic>
#include <cstdint>

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "mc_engine/online/online_common.h"

REX_EXTERN(__imp__rex_sub_8226BAD0);
REX_EXTERN(__imp__rex_sub_82295BC8);
REX_EXTERN(__imp__rex_sub_8227D1B0);
REX_EXTERN(rex_sub_822701C8);  // (sessions, name): the attributes of a session

namespace larecomp::race_rules {
namespace {

constexpr uint32_t kSessions = 0x8286D800, kSessionName = 0x8202F5BC;

constexpr uint32_t kRaceOptions = 18;

// The room's rules, everything allowed until a host says otherwise. Written by the game thread, read by the cars' updates.
std::atomic<uint8_t> g_rules{7};

uint8_t Pack(const Rules& rules) {
    return uint8_t((rules.two_wheels ? 1 : 0) | (rules.hydraulics ? 2 : 0) | (rules.shifting ? 4 : 0));
}
Rules Current() {
    const uint8_t bits = g_rules.load(std::memory_order_relaxed);
    return {(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0};
}

void Set(const Rules& rules, const char* from) {
    if (g_rules.exchange(Pack(rules), std::memory_order_relaxed) == Pack(rules)) return;
    LARECOMP_APP_INFO("[race-rules] {}: two wheels {}, hydraulics {}, shifting {}", from, rules.two_wheels ? "on" : "off",
                      rules.hydraulics ? "on" : "off", rules.shifting ? "on" : "off");
}

}  // namespace

}  // namespace larecomp::race_rules

using namespace larecomp::race_rules;

extern "C" REX_FUNC(rex_sub_8226BAD0) {
    Set(kDefault, "a room of the game's own");
    __imp__rex_sub_8226BAD0(ctx, base);
}

extern "C" REX_FUNC(rex_sub_82295BC8) {
    auto* memory = larecomp::guest::AddressSpace();
    if (memory && ctx.r4.u32 == kRaceOptions && ctx.r5.u32) {
        const uint32_t attributes = ctx.r3.u32, block = ctx.r5.u32;
        const uint32_t session =
            larecomp::guest::Call<uint32_t>(rex_sub_822701C8, GuestRead32(memory, kSessions), kSessionName);
        if (attributes == session) Write(memory->TranslateVirtual<uint8_t*>(block), Current());
    }
    __imp__rex_sub_82295BC8(ctx, base);
}

extern "C" REX_FUNC(rex_sub_8227D1B0) {
    auto* memory = larecomp::guest::AddressSpace();
    if (memory && ctx.r4.u32) Set(Read(memory->TranslateVirtual<uint8_t*>(ctx.r4.u32)), "the host's race options");
    __imp__rex_sub_8227D1B0(ctx, base);
}

#endif  // REXGLUE_HAS_XEO3_TARGET
