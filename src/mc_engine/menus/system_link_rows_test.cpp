// The rows online play adds to the SYSTEM LINK and XBOX LIVE menus (system_link_rows.h).
#include "system_link_rows.h"
#include "../online/name_resolver_game.h"
#include "../online/online_speak_live.h"
#include "../online/online_switch_check.h"
#include "../online/server_alias.h"
#include "../online/server_alias_game.h"
#include <atomic>
#include <cstdio>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>
namespace {
int g_checks = 0, g_failed = 0;
// A server that takes only games newer than this one.
constexpr larecomp::online_version::Range kTooNew{larecomp::online_version::kGame + 1, larecomp::online_version::kGame + 1, true};
void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) std::printf("FAIL: %s\n", what), ++g_failed;
}
struct Rows {
    uint32_t next = 100;
    std::vector<uint32_t> lan, live;
    std::map<std::string, uint32_t> ids;
    std::map<std::string, std::string> labels;
    uint32_t New(const char* key) { return ids[key] = ++next; }
    void Text(const char* key, const char* text) { labels[key] = text; }
    void Append(uint32_t menu, uint32_t row) { (menu == 1 ? lan : live).push_back(row); }
};
}  // namespace
namespace larecomp::relay_info {
std::string configured_host = "127.0.0.1";
uint16_t configured_port = 31000;
online_version::Range range{2, 2, true};
bool cached = true;
int connection_queries = 0;
void ConfiguredServer(std::string& host, uint16_t& port) {
    host = configured_host;
    port = configured_port;
}
std::string queried_host;
online_version::Range ConnectionRange(const std::string& host, uint16_t) {
    queried_host = host;
    ++connection_queries;
    return range;
}
bool LookupCachedRange(const std::string&, uint16_t, online_version::Range* out) {
    if (!cached) return false;
    if (out) *out = range;
    return true;
}
}  // namespace larecomp::relay_info
namespace larecomp::online {
std::string name_address;  // what a server name answers; empty: it never does
std::vector<std::string> awaited;
bool AwaitServerAddress(const std::string& host, std::string* number) {
    awaited.push_back(host);
    *number = ServerNames::IsNumber(host) ? host : name_address;
    return !number->empty();
}
// The boot's choice of online version (online_speak_live.h).
std::vector<std::string> chosen;
void ChooseVersion(const std::string& host, uint16_t port, const online_version::Range& range) {
    chosen.push_back(host + ":" + std::to_string(port) + " " + std::to_string(range.min));
}
}  // namespace larecomp::online
namespace larecomp::server_auto {
void StartForGame() {}
void BeforeOnline() {}
}  // namespace larecomp::server_auto
namespace larecomp::server_alias {
void StartForGame(Resolver) {}
}  // namespace larecomp::server_alias
namespace larecomp {
std::vector<std::string> toast_notices;
void OnlineToastNotice(const char* message) {
    toast_notices.push_back(message ? message : "");
}
}  // namespace larecomp
// Run the pause menu entry points with a registered setting and two guest menus.
namespace larecomp::cvar {
using Callback = void (*)(std::string_view, std::string_view);
std::string_view flag, info_key, read_key, callback_key;
Callback callback = nullptr;
std::vector<std::string> writes;
bool GetFlagInfo(const char* key) {
    info_key = key;
    return true;
}
std::string_view GetFlagByName(const char* key) {
    read_key = key;
    return flag;
}
void RegisterChangeCallback(const char* key, Callback fn) {
    callback_key = key;
    callback = fn;
}
bool SetFlagByName(const char* key, std::string_view value) {
    writes.push_back(std::string(key) + "=" + std::string(value));
    flag = value;
    return true;
}
}
namespace {
std::string_view toml, toml_key;
std::vector<std::string> deferred;
std::vector<bool> requests;
Rows guest;
constexpr auto kOnlineEnableCvar = "mcla_online_enable";
constexpr auto kLanMenuName = "LAN", kLiveMenuName = "Online";
constexpr uint32_t kFindStateByNameFn = 1;
std::atomic<int> g_online_boot{-1};
std::atomic<bool> g_lan_items_added{false};
std::atomic<uint32_t> g_lan_state{}, g_lan_online{}, g_lan_browser{}, g_lan_friends{};
std::atomic<uint32_t> g_live_state{}, g_live_browser{}, g_live_friends{};
struct OnlineSwitchUiState {
    std::mutex mutex;
    larecomp::online_version::OnlineSwitchCheck check;
    bool from_f4 = false;
};
OnlineSwitchUiState g_online_switch;
std::atomic<bool> g_setting_online_cvar{false};
std::atomic<bool> g_online_cvar_reset{false};
struct StartedCheck {
    std::string host;
    uint16_t port;
    bool from_f4;
};
std::vector<StartedCheck> started_checks;
std::string refusal_message;
bool refusal_from_f4 = false;
bool refused_called = false;
int ConfigPath() { return 0; }
std::string_view TomlLineValue(int, const char* key) {
    toml_key = key;
    return toml;
}
void SetDeferred(const char* key, const char* value) {
    deferred.push_back(std::string(key) + "=" + value);
}
bool SystemLinkOnlineSettingCvar() { return false; }
void SystemLinkOnlineRequest(bool on) { requests.push_back(on); }
bool client_gave_up = false;
bool SystemLinkClientGaveUp() { return client_gave_up; }
void StartOnlineSwitchCheck(const std::string& host, uint16_t port, bool from_f4) {
    started_checks.push_back({host, port, from_f4});
}
void OnlineSwitchRefused(const char* message, bool from_f4) {
    refused_called = true;
    refusal_message = message ? message : "";
    refusal_from_f4 = from_f4;
}
uint32_t GetEnginePtr() { return 1; }
uint32_t AllocGuestString(std::string_view key) { return key == "LAN" ? 1 : 2; }
uint32_t CallGuestFn2(uint32_t, uint32_t, uint32_t name) { return name; }
uint32_t CreateNewMenuState(const char* key) { return guest.New(key); }
void EnsureStringTableText(const char* key, const char* text) { guest.Text(key, text); }
void GuestAppendMenuItem(uint32_t parent, uint32_t child) { guest.Append(parent, child); }
#define MC_INFO(...) ((void)0)
#define MC_WARN(...) ((void)0)
#include "online_menu.inc"
#undef MC_WARN
#undef MC_INFO
}  // namespace

int main() {
    namespace cvar = larecomp::cvar;
    cvar::flag = "true";
    InitOnlineSettings();
    Check(cvar::info_key == kOnlineEnableCvar && cvar::read_key == kOnlineEnableCvar && g_online_boot == 1,
          "online flag boots online");
    Check(deferred.empty(), "a command-line choice alone is not saved");
    Check(cvar::callback_key == kOnlineEnableCvar && cvar::callback, "online callback registered");
    if (cvar::callback) cvar::callback(kOnlineEnableCvar, "true");
    Check(requests == std::vector<bool>{true}, "callback requests online play");
    Check(deferred == std::vector<std::string>{"mcla_online_enable=true"}, "callback saves the online choice");

    deferred.clear();
    cvar::flag = "false";
    toml = "true";
    InitOnlineSettings();
    Check(g_online_boot == 0, "offline boot still initializes online settings");
    Check(toml_key == kOnlineEnableCvar && deferred == std::vector<std::string>{"mcla_online_enable=true"},
          "offline boot preserves the online choice from larecomp.toml");
    EnsureLanOnlineItems();
    Check(guest.lan.size() == 3 && guest.live.size() == 2 && g_lan_online == guest.lan.front(),
          "pause menu installs online rows even when starting offline");

    // Boot with online on against a refusing range: the notice is held, the
    // setting goes back to false, and the boot answer is offline.
    deferred.clear();
    requests.clear();
    cvar::writes.clear();
    larecomp::toast_notices.clear();
    cvar::flag = "true";
    toml = "";
    larecomp::relay_info::range = kTooNew;
    larecomp::relay_info::cached = true;
    g_online_boot = -1;
    InitOnlineSettings();
    Check(g_online_boot == 0 && !larecomp::toast_notices.empty() &&
              larecomp::toast_notices[0].find("too old") != std::string::npos &&
              cvar::writes == std::vector<std::string>{"mcla_online_enable=false"} && deferred.empty(),
          "boot refusal holds the version words and switches the setting off");

    // F4 on a cold cache: the change callback starts the background check and
    // makes no request itself; a cached refusing range shows the words.
    larecomp::relay_info::range = {2, 2, true};
    larecomp::relay_info::cached = false;
    deferred.clear();
    requests.clear();
    started_checks.clear();
    cvar::flag = "true";
    InitOnlineSettings();
    if (cvar::callback) cvar::callback(kOnlineEnableCvar, "true");
    Check(started_checks.size() == 1 && started_checks[0].from_f4 &&
              started_checks[0].host == "127.0.0.1" && started_checks[0].port == 31000 &&
              requests.empty() && deferred.empty(),
          "F4 cold-cache callback starts the check without a request");

    larecomp::relay_info::range = kTooNew;
    larecomp::relay_info::cached = true;
    refused_called = false;
    requests.clear();
    deferred.clear();
    InitOnlineSettings();
    if (cvar::callback) cvar::callback(kOnlineEnableCvar, "true");
    Check(refused_called && refusal_from_f4 && refusal_message.find("too old") != std::string::npos &&
              requests.empty() && deferred.empty(),
          "F4 cached refusal shows the version words and makes no request");

    // Off from F4 is kept for the file; the client giving up is not.
    requests.clear();
    deferred.clear();
    if (cvar::callback) cvar::callback(kOnlineEnableCvar, "false");
    Check(requests == std::vector<bool>{false} && deferred == std::vector<std::string>{"mcla_online_enable=false"},
          "F4 off saves the player's choice");
    requests.clear();
    deferred.clear();
    client_gave_up = true;
    if (cvar::callback) cvar::callback(kOnlineEnableCvar, "false");
    Check(requests == std::vector<bool>{false} && deferred.empty(), "a client that gave up leaves the choice saved");
    client_gave_up = false;

    // Boot online on a server with a name: the game's thread only waits for the address, and asks the number.
    namespace names = larecomp::online;
    larecomp::relay_info::range = {3, 3, true};
    larecomp::relay_info::cached = true;
    larecomp::relay_info::configured_host = "relay.example";
    larecomp::toast_notices.clear();
    cvar::flag = "true";
    names::name_address = "192.0.2.7";
    names::awaited.clear();
    names::chosen.clear();
    g_online_boot = -1;
    InitOnlineSettings();
    Check(names::chosen == std::vector<std::string>{"relay.example:31000 3"},
          "boot chooses the online version from the server's range, under the server's shown name");
    Check(g_online_boot == 1 && names::awaited == std::vector<std::string>{"relay.example"} &&
              larecomp::relay_info::queried_host == "192.0.2.7",
          "boot waits for the name and queries its address");

    // And one that never answers: offline, said so, and no query of the name.
    larecomp::relay_info::queried_host.clear();
    cvar::writes.clear();
    cvar::flag = "true";
    names::name_address.clear();
    g_online_boot = -1;
    InitOnlineSettings();
    Check(g_online_boot == 0 && larecomp::relay_info::queried_host.empty() &&
              cvar::writes == std::vector<std::string>{"mcla_online_enable=false"} &&
              larecomp::toast_notices == std::vector<std::string>{
                                             "The server did not answer: online could not be switched on"},
          "boot with a name that does not answer starts offline and says so");

    Rows rows;
    const mcla_menu::OnlineMenuIds lan = mcla_menu::AddSystemLinkRows(
        1, [&](const char* k) { return rows.New(k); },
        [&](const char* k, const char* t) { rows.Text(k, t); },
        [&](uint32_t m, uint32_t r) { rows.Append(m, r); });
    Check(rows.lan.size() == 3 && rows.lan[0] == lan.online && rows.lan[1] == lan.browser &&
              rows.lan[2] == lan.friends,
          "SYSTEM LINK gets ONLINE, SERVER BROWSER and FRIENDS");
    Check(rows.labels[mcla_menu::kOnlineRowKey] == "ONLINE" &&
              rows.labels[mcla_menu::kLanBrowserKey] == "SERVER BROWSER" &&
              rows.labels[mcla_menu::kLanFriendsKey] == "FRIENDS",
          "the SYSTEM LINK row labels");
    Check(rows.ids[mcla_menu::kLanBrowserKey] == lan.browser &&
              rows.ids[mcla_menu::kLanFriendsKey] == lan.friends,
          "the SYSTEM LINK row keys");
    Check(mcla_menu::kOnlineElementType == 4 && mcla_menu::OnlineElementSelect(true) == 1 &&
              mcla_menu::OnlineElementSelect(false) == 0,
          "the ONLINE row is a checkbox (type 4, select 1 when checked)");
    const mcla_menu::OnlineMenuIds live = mcla_menu::AddLiveRows(
        2, [&](const char* k) { return rows.New(k); },
        [&](const char* k, const char* t) { rows.Text(k, t); },
        [&](uint32_t m, uint32_t r) { rows.Append(m, r); });
    Check(rows.live.size() == 2 && rows.live[0] == live.browser && rows.live[1] == live.friends &&
              rows.labels[mcla_menu::kLiveBrowserKey] == "SERVER BROWSER" &&
              rows.labels[mcla_menu::kLiveFriendsKey] == "FRIENDS",
          "XBOX LIVE gets SERVER BROWSER then FRIENDS");
    Rows none;
    const mcla_menu::OnlineMenuIds missing = mcla_menu::AddSystemLinkRows(
        1, [](const char*) { return uint32_t{0}; },
        [&](const char* k, const char* t) { none.Text(k, t); },
        [&](uint32_t m, uint32_t r) { none.Append(m, r); });
    Check(missing.online == 0 && none.lan.empty(), "a missing ONLINE row adds no rows");
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
