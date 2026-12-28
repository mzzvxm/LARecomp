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

  REX_SETTING(bool, online_chat, true, "Text chat with the players of the online session.");
  REX_SETTING(i32, online_chat_popup_seconds, 8,
              "How long a new chat line stays on screen with the box closed. 0 = never shown that way.");
  REX_SETTING(i32, online_chat_popup_lines, 4, "How many chat lines are shown with the box closed.",
              rex::Range{1, 10});
  REX_SETTING(i32, online_chat_opacity, 85, "Chat box background, in percent. 0 = text only.",
              rex::Range{0, 100});
  REX_SETTING(i32, online_chat_popup_opacity, 50,
              "Background of the chat lines shown with the box closed, in percent. 0 = text only.",
              rex::Range{0, 100});
  REX_SETTING(i32, online_chat_text_size, 100, "Chat text size, in percent.", rex::Range{60, 160});
  REX_SETTING(bool, online_chat_timestamps, false, "Show the time of each chat line.");
  REX_SETTING(bool, online_chat_name_colors, true, "A colour of its own for each player's name in the chat.");
  REX_SETTING(bool, online_chat_close_on_send, false, "Close the chat box after a message is sent.");
  REX_SETTING(double, online_chat_x, -1.0,
              "Chat box position, 0 = left edge, 1 = right edge. Set by dragging the box. -1 = default.",
              rex::Range{-1, 1});
  REX_SETTING(double, online_chat_y, -1.0,
              "Chat box position, 0 = top edge, 1 = bottom edge. Set by dragging the box. -1 = default.",
              rex::Range{-1, 1});
  REX_SETTING(double, online_chat_width, -1.0,
              "Chat box width as a share of the screen. Set by dragging the box's edges. -1 = default.",
              rex::Range{-1, 1});
  REX_SETTING(double, online_chat_height, -1.0,
              "Chat box height as a share of the screen. Set by dragging the box's edges. -1 = default.",
              rex::Range{-1, 1});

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
constinit inline auto& online_chat = g_online.online_chat;
constinit inline auto& online_chat_popup_seconds = g_online.online_chat_popup_seconds;
constinit inline auto& online_chat_popup_lines = g_online.online_chat_popup_lines;
constinit inline auto& online_chat_opacity = g_online.online_chat_opacity;
constinit inline auto& online_chat_popup_opacity = g_online.online_chat_popup_opacity;
constinit inline auto& online_chat_text_size = g_online.online_chat_text_size;
constinit inline auto& online_chat_timestamps = g_online.online_chat_timestamps;
constinit inline auto& online_chat_name_colors = g_online.online_chat_name_colors;
constinit inline auto& online_chat_close_on_send = g_online.online_chat_close_on_send;
constinit inline auto& online_chat_x = g_online.online_chat_x;
constinit inline auto& online_chat_y = g_online.online_chat_y;
constinit inline auto& online_chat_width = g_online.online_chat_width;
constinit inline auto& online_chat_height = g_online.online_chat_height;

}  // namespace larecomp::settings
