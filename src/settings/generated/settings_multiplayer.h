#pragma once
// LARecomp settings declared through REX_SETTING.
// All setting owners share the scope "larecomp". Members retain
// the names players know, so `larecomp.<name>` is the full name and `<name>` stays an alias (RegisterAll).

#include <string>

#include <rex/setting.h>
#include <rex/types.h>
#include "settings/immortal.h"

namespace larecomp::settings {

class MultiplayerSettings final : public rex::SettingOwner {
 public:
  MultiplayerSettings() : SettingOwner("larecomp") {}

  REX_SETTING(std::string, join_server, "", "Launch argument, never saved: join a server by itself once the city is up. "
                      "host[:port] = Cruise on it, host[:port],race = Race on it, "
                      "host[:port],room:<gamertag> = the room that player hosts. Switches online on "
                      "for this run, on that server (the same as mcla_online_enable and "
                      "mcla_online_server on the command line). The result is in the log and in "
                      "logs/join_server.txt.", rex::kDebugOnly);

  REX_SETTING(bool, leaderboards_diag, false, "Log every leaderboard read and write in detail.", rex::kDebugOnly);

  REX_SETTING(bool, leaderboards_enabled, true, "Leaderboards: serve the Xbox LIVE stats boards (race wins, battle modes, "
                    "race times) from our own backend, shared through the Rate My Ride "
                    "server. Off = stock behaviour (empty boards).");

  REX_SETTING(bool, online_diag, false, "Log online session content masks and the valid-vehicle count at the join "
                    "content check. Used to confirm whether the host's session properties "
                    "transported. Verbose; leave off for normal play.", rex::kDebugOnly);

  REX_SETTING(bool, online_ignore_content_check, true, "Ignore the session DLC/content compatibility check when joining or hosting "
                    "online. The check is symmetric and fails on any mask difference, so it "
                    "wrongly demands DLC (South Central) even when nobody owns any. Turn off to "
                    "restore the stock behaviour.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_online_auto, true, "Play on the closer of the two official servers. Picking a server "
                    "yourself turns this off.");

  REX_SETTING(std::string, mcla_online_auto_last, "us", "The server the automatic choice picked last (us or europe).",
              rex::kDebugOnly);

  REX_SETTING(std::string, mcla_online_test_pair, "", "For tests: two loopback addresses, comma separated, in place of the "
                      "two official servers. Read at start.", rex::kDebugOnly);

  REX_SETTING(std::string, online_master_server, "play.larecomp.com:31003", "Server list for the server browser: host or host:port of a "
                      "larecomp_master_server (port 31003 if omitted). Blank (empty or only spaces) "
                      "= no list: only server_browser_servers and the current server. Deleting "
                      "the setting brings the default back.");

  REX_SETTING(bool, online_race_prop_guard, true, "Skip the physics update of a prop whose owner is broken instead of "
                    "crashing. Starting an online race re-syncs every race prop.", rex::kDebugOnly);

  REX_SETTING(std::string, online_race_prop_watch, "", "Diagnostic: guest address (hex) of a prop inst. Its owner's inst word "
                      "is polled every frame and every change is logged. Empty = off.", rex::kDebugOnly);

  REX_SETTING(std::string, online_site, "https://larecomp.com", "The website that registers your name: https://name, or http://localhost:port for a site on this PC.", rex::kDebugOnly);

  REX_SETTING(bool, server_browser_open_at_start, false, "For pictures: open the server browser once the city is up.",
              rex::kDebugOnly);

  REX_SETTING(bool, rmr_diag, false, "Log every Rate My Ride request and record in detail.", rex::kDebugOnly);

  REX_SETTING(bool, rmr_enabled, true, "Rate My Ride: serve the mode from our own backend instead of Rockstar's "
                    "dead server. Off = stock behaviour (\"server not available\").");

  REX_SETTING(std::string, rmr_server, "", "Rate My Ride server as host[:port], used only while online is on. Empty = the online relay host "
                      "(mcla_online_server) when online is enabled, otherwise a local store "
                      "shared by the profiles on this PC. \"local\" forces the local store.");

  REX_SETTING(std::string, server_browser_pending, "", "Set by the server browser when a room needs another server: the room to "
                      "offer right after the restart (address|vip|label). Cleared once used.", rex::kDebugOnly);

  REX_SETTING(std::string, server_browser_servers, "", "Your own servers for the server browser, comma-separated host:port.");

  REX_SETTING(bool, server_browser_show_icons, true, "Server browser: show each server's icon.");

  REX_SETTING(bool, online_car_guard_notice, true, "Say when a car had tuning values the game cannot produce and was fixed: "
    "a message box for the car you drive, when "
    "you are not racing, one line in the chat for another player's. The car is fixed "
    "either way.");

  REX_SETTING(bool, online_hardtop_repair, true, "Take the roof off your own Cobra or Murcielago Roadster. The game puts "
    "it on other players' cars in big sessions, and a car of yours that got it kept it. Off leaves the save as it is.",
    rex::kDebugOnly);

  REX_SETTING(std::string, decals_show, "everyone", "Whose player-made decals are downloaded and shown on other cars online: everyone, friends, or nobody. "
    "Your own are always shown to you.", rex::Allowed("everyone", "friends", "nobody"));

  REX_SETTING(bool, decals_keep, true, "Keep downloaded decals on this PC, so a car seen again shows them at once. "
    "Off: they are deleted when you leave the room. They never become part of your own decals either way.");

  REX_SETTING(i32, decals_cache_mb, 250, "The most space downloaded decals may take, in MB. The ones not seen for longest are deleted first.", rex::Range{50, 4000});

  REX_SETTING(bool, decals_allow_saving, true, "Let other players save the decals of your car as their own. "
    "Off: their game does not offer it.");

};

inline larecomp::StaticImmortal<MultiplayerSettings> g_multiplayer_storage;
inline constexpr MultiplayerSettings& g_multiplayer = g_multiplayer_storage.value;

constinit inline auto& join_server = g_multiplayer.join_server;
constinit inline auto& leaderboards_diag = g_multiplayer.leaderboards_diag;
constinit inline auto& leaderboards_enabled = g_multiplayer.leaderboards_enabled;
constinit inline auto& online_diag = g_multiplayer.online_diag;
constinit inline auto& online_ignore_content_check = g_multiplayer.online_ignore_content_check;
constinit inline auto& online_master_server = g_multiplayer.online_master_server;
constinit inline auto& online_race_prop_guard = g_multiplayer.online_race_prop_guard;
constinit inline auto& online_race_prop_watch = g_multiplayer.online_race_prop_watch;
constinit inline auto& online_site = g_multiplayer.online_site;
constinit inline auto& rmr_diag = g_multiplayer.rmr_diag;
constinit inline auto& rmr_enabled = g_multiplayer.rmr_enabled;
constinit inline auto& rmr_server = g_multiplayer.rmr_server;
constinit inline auto& server_browser_pending = g_multiplayer.server_browser_pending;
constinit inline auto& server_browser_servers = g_multiplayer.server_browser_servers;
constinit inline auto& server_browser_show_icons = g_multiplayer.server_browser_show_icons;
constinit inline auto& online_car_guard_notice = g_multiplayer.online_car_guard_notice;
constinit inline auto& online_hardtop_repair = g_multiplayer.online_hardtop_repair;
constinit inline auto& decals_show = g_multiplayer.decals_show;
constinit inline auto& decals_keep = g_multiplayer.decals_keep;
constinit inline auto& decals_cache_mb = g_multiplayer.decals_cache_mb;
constinit inline auto& decals_allow_saving = g_multiplayer.decals_allow_saving;

}  // namespace larecomp::settings
