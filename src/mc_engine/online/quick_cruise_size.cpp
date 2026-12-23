// Size of the cruise room the game opens by itself.
//
// Quick Cruise, and joining a server that has no room, end in the menu state
// QuickMatchCreating (tune/ui/net/main.sc.xml) when the search finds nothing.
// It calls net.DefaultAnyUnsetOptions (sub_82289F20), which gives every session
// setting still at -1 its default, and then net.CreateGame. Nothing on that way
// sets MaxPlayers, so the room gets min(netMaxPlayers,
// GamePolicies.DefaultMaxPlayers) = 8 (case 7, @0x8228A100).
//
// Here an unset MaxPlayers becomes net_max_players first, for a cruise that is
// not ranked. It is written before the game's own pass so that the settings
// which depend on it (Traffic, case 3) see the room's real size. Races keep the
// game's 8, and a size picked in the host menu is never -1. The search is over
// by then, so what it finds does not change.
//
// The settings are records of 76 bytes, value at +72, in the table
// **(dword_8286D800 + 4304): 0 GameMode {Single, Cruise}, 8 MaxPlayers,
// 31 GameType {Ranked, Standard}.

#include "max_players.h"

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>

#include <cstdint>
#include <cstring>

#include "larecomp_log.h"

REX_EXTERN(__imp__rex_sub_82289F20);  // net.DefaultAnyUnsetOptions

namespace {

constexpr uint32_t kNetMgrPtr = 0x8286D800;
constexpr uint32_t kOptionsAt = 4304;
constexpr uint32_t kGameModeValue = 72;
constexpr uint32_t kMaxPlayersValue = 8 * 76 + 72;
constexpr uint32_t kGameTypeValue = 31 * 76 + 72;
constexpr uint32_t kUnset = 0xFFFFFFFF;
constexpr uint32_t kCruise = 1;
constexpr uint32_t kRanked = 0;

uint32_t Read32(const uint8_t* base, uint32_t address) {
    uint32_t value;
    std::memcpy(&value, base + address, sizeof(value));
    return __builtin_bswap32(value);
}

void Write32(uint8_t* base, uint32_t address, uint32_t value) {
    value = __builtin_bswap32(value);
    std::memcpy(base + address, &value, sizeof(value));
}

}  // namespace

extern "C" REX_FUNC(rex_sub_82289F20) {
    const uint32_t manager = Read32(base, kNetMgrPtr);
    const uint32_t holder = manager ? Read32(base, manager + kOptionsAt) : 0;
    const uint32_t options = holder ? Read32(base, holder) : 0;
    if (options && Read32(base, options + kGameModeValue) == kCruise &&
        Read32(base, options + kGameTypeValue) != kRanked &&
        Read32(base, options + kMaxPlayersValue) == kUnset) {
        const int players = net_limits::MaxPlayers();
        Write32(base, options + kMaxPlayersValue, uint32_t(players));
        LARECOMP_APP_INFO("[max-players] no cruise found: opening one for {} players", players);
    }
    __imp__rex_sub_82289F20(ctx, base);
}
#endif
