#pragma once
// LARecomp settings declared through REX_SETTING.
// All setting owners share the scope "larecomp". Members retain
// the names players know, so `larecomp.<name>` is the full name and `<name>` stays an alias (RegisterAll).

#include <string>

#include <rex/setting.h>
#include <rex/types.h>
#include "settings/immortal.h"

namespace larecomp::settings {

class OnlineSettings final : public rex::SettingOwner {
 public:
  OnlineSettings() : SettingOwner("larecomp") {}

  REX_SETTING(bool, net_lift_big_session_limits, false, "Sessions of more than 8 players keep damage, debris, world props, the Traffic option and the "
    "default session settings that MCLA turns off above 8. Applies to the next "
    "session you host or join.");

  REX_SETTING(i32, net_max_players, 31, "Largest MaxPlayers the host menu offers (2..31). 16 is the game's own limit; above 16 "
    "the menu lists 2, 4, ... and the odd value itself as the last entry.", rex::kRequiresRestart);

  REX_SETTING(i32, net_sync_near_ms, 0, "Shortest time between two sends of your car to a player near you, "
    "in ms. 0 keeps the game's 250 (4 a second). 50 sends 20 a second up close; the rate far away is unchanged.");

  REX_SETTING(i32, net_sync_blend_ms, 0, "Time the game takes to move a remote car onto a new state, in ms. "
    "0 keeps the game's 200.");

  REX_SETTING(i32, net_sync_max_ms, 0, "Longest time between two sends of your car to any player, in ms (far away players get this). "
    "0 keeps the game's 1000. 500 halves the worst gap. Never below net_sync_near_ms.");

  REX_SETTING(i32, net_sync_atten_m, 0, "Distance in metres up to which a player gets your car at the near rate; beyond it "
    "the rate falls in proportion. 0 keeps the game's 100. 250 keeps the near rate up to 250 m.");

  REX_SETTING(bool, net_sync_blend_from_vis, false, "Let the game restart the slide of a remote car from the pose on screen "
    "every frame (its own BlendFromLastVisState switch). It changes the shape of the slide only: the game still puts the "
    "car back on its last physics pose when a state arrives. Off keeps the game's setting.");

  REX_SETTING(bool, net_sync_priority, false, "Send your car to a player at once, without waiting for the timer, when it has left "
    "the straight line the other game is following (brake, hit, respawn). At most 20 sends a second to one player. "
    "Old versions of the game receive it unchanged.");

  REX_SETTING(bool, net_sync_trace, false, "Diagnostic: log the distance to the first other player on every update.", rex::kDebugOnly);

};

inline larecomp::StaticImmortal<OnlineSettings> g_online_storage;
inline constexpr OnlineSettings& g_online = g_online_storage.value;

constinit inline auto& net_lift_big_session_limits = g_online.net_lift_big_session_limits;
constinit inline auto& net_sync_atten_m = g_online.net_sync_atten_m;
constinit inline auto& net_sync_blend_from_vis = g_online.net_sync_blend_from_vis;
constinit inline auto& net_sync_blend_ms = g_online.net_sync_blend_ms;
constinit inline auto& net_sync_max_ms = g_online.net_sync_max_ms;
constinit inline auto& net_sync_near_ms = g_online.net_sync_near_ms;
constinit inline auto& net_sync_priority = g_online.net_sync_priority;
constinit inline auto& net_sync_trace = g_online.net_sync_trace;
constinit inline auto& net_max_players = g_online.net_max_players;

}  // namespace larecomp::settings
