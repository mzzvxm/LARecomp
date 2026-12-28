// The online switch and the change of server (system_link_switch.inc) against a made-up game, online client and
// name server. No network.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "name_resolver_game.h"
#include "online_speak_live.h"
#include "server_alias.h"
#include "server_auto_game.h"
#include "system_link.h"

struct PPCRegister {
    uint64_t u64 = 1;
};

namespace larecomp::cvar {
bool SetFlagByName(std::string_view name, std::string_view value);
}

namespace {

using std::chrono::milliseconds;

int g_checks = 0, g_failed = 0;
void Check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) std::printf("FAIL: %s\n", what.c_str()), ++g_failed;
}

// The settings.
std::map<std::string, std::string> g_settings;

// The name server: how long each name takes and what it answers.
struct Name {
    milliseconds takes{0};
    std::string address;  // empty: the name has none
};
std::mutex g_names_mutex;
std::map<std::string, Name> g_name_server;

std::vector<std::string> AskNameServer(const std::string& host) {
    Name name;
    {
        std::lock_guard<std::mutex> lock(g_names_mutex);
        name = g_name_server[host];
    }
    std::this_thread::sleep_for(name.takes);
    if (name.address.empty()) return {};
    return {name.address};
}

void Answers(const std::string& host, int ms, const std::string& address) {
    std::lock_guard<std::mutex> lock(g_names_mutex);
    g_name_server[host] = {milliseconds(ms), address};
}

// The game waits 400 ms for a name, the online client 100 ms.
larecomp::online::ServerNames* g_names = nullptr;

std::string Host(const std::string& server) { return server.substr(0, server.rfind(':')); }

// Servers that never answer, and the times the game's thread waited for one.
std::set<std::string> g_silent;
int g_waits = 0;
// Who is writing: the SDK and the menu run on a guest thread, the F4 overlay does not.
bool g_guest_thread = true;
// The sockets were closed with online on, so what the game sends then still reached the server.
bool g_closed_online = false;
// The online choice held for larecomp.toml.
bool g_saved_online = false;

// The online client, as the SDK's: it connects when the game asks for its address, and one that cannot resolve a
// new server stays on the old one.
struct Client {
    std::string endpoint, address;  // what it was last connected to
    bool busy = false;              // its sockets are still open, so a new server is put off
    std::chrono::steady_clock::time_point gave_up{};

    // Asked for the address with a silent server set: it switches online off, and waits for the server first
    // unless it has only just given up.
    bool Silent() {
        if (g_settings["mcla_online_enable"] != "true" || !g_silent.count(g_settings["mcla_online_server"]))
            return false;
        const auto now = std::chrono::steady_clock::now();
        if (now - gave_up >= milliseconds(100)) ++g_waits, gave_up = now;
        larecomp::cvar::SetFlagByName("mcla_online_enable", "false");
        return true;
    }

    void Connect() {
        if (g_settings["mcla_online_enable"] != "true" || Silent()) return;
        const std::string server = g_settings["mcla_online_server"];
        if (server == endpoint || (busy && !endpoint.empty())) return;
        std::string number;
        if (g_names->Resolve(Host(server), &number)) {
            g_names->Given(Host(server));
            endpoint = server;
            address = number;
        } else if (endpoint.empty()) {
            larecomp::cvar::SetFlagByName("mcla_online_enable", "false");
        }
    }
} g_client;

int g_resets = 0, g_chosen = 0, g_choice_failed = 0;
std::vector<std::string> g_saved, g_notices;
bool g_session = false;
// The choice of online version (online_speak_live.h): the servers it was asked about, and whether it answers.
std::vector<std::string> g_version_asked;
bool g_version_ready = true;
bool g_cancel_on_answer = false;
int g_version_forgotten = 0;

}  // namespace

namespace larecomp::online {
int applied_versions = 0;
void ApplyVersion() { ++applied_versions; }
bool PrepareVersion(const std::string& server, uint64_t) {
    g_version_asked.push_back(server);
    if (g_version_ready && g_cancel_on_answer) {
        g_cancel_on_answer = false;
        SystemLinkOnlineRequest(false);
    }
    return g_version_ready;
}
void ForgetVersion() { ++g_version_forgotten; }
}  // namespace larecomp::online

namespace larecomp {
namespace cvar {
std::string GetFlagByName(std::string_view name) { return g_settings[std::string(name)]; }
bool SetFlagByName(std::string_view name, std::string_view value) {
    g_settings[std::string(name)] = value;
    // pause_menu.cpp's change callback.
    if (name == "mcla_online_enable" && !SystemLinkOnlineSettingCvar()) {
        SystemLinkOnlineRequest(value == "true");
        if (value == "true" || !SystemLinkClientGaveUp()) g_saved_online = value == "true";
    }
    return true;
}
}  // namespace cvar
bool SetCvarForScene(std::string_view name, std::string_view value) {
    g_settings[std::string(name)] = value;
    return true;
}
void OnlineToastNotice(const char* text) { g_notices.push_back(text); }
namespace server_auto {
void BeforeOnline() {}
bool ChooseServer() {
    ++g_chosen;
    return true;
}
void ChoiceFailed(bool) { ++g_choice_failed; }
}  // namespace server_auto
namespace online {
ServerNames::Step CheckServerName(const std::string& server) { return g_names->Check(Host(server)); }
void EndServerNameWait() { g_names->EndWait(); }
bool ClientIsOn(const std::string& server) { return g_names->ClientOn(Host(server)); }
}  // namespace online
namespace profiles {
struct ConfigEdit {
    std::string name;
    std::string value;
};
std::string QuoteTomlString(const std::string& text) { return text; }
bool EditConfig(const std::filesystem::path&, const std::vector<ConfigEdit>& edits) {
    for (const ConfigEdit& edit : edits)
        if (edit.name == "mcla_online_server") g_saved.push_back(edit.value);
    return true;
}
}  // namespace profiles
}  // namespace larecomp
namespace rex::platform {
std::filesystem::path GetExecutableFolder() { return "."; }
}  // namespace rex::platform

bool SystemLinkSessionUp() { return g_session; }
bool SystemLinkOnGuestThread() { return g_guest_thread; }
bool SystemLinkSavedChoice() { return g_saved_online; }
void SystemLinkKeepChoice(bool on) { g_saved_online = on; }

namespace {
int g_memory;
int* Mem() { return &g_memory; }
void RefreshLocalPlayers(int*) {}
}  // namespace

#define LARECOMP_APP_INFO(...) ((void)0)
#define LARECOMP_APP_WARN(...) ((void)0)
#include "system_link_switch.inc"

namespace {

// One net update, 10 ms of it. A reset closes the sockets, brings the link back on the next update and reopens
// them two later, which is where the client is asked.
void Frame() {
    static int down = 0, reopen = 0;
    PPCRegister link;
    if (down) {
        down = 0;
        Hook_NetLinkWhileDown(link);
        reopen = 2;
    } else {
        Hook_NetLinkWhileUp(link);
        if (link.u64 == 0) {
            ++g_resets;
            down = 1;
            // The sockets close, and in the same update the game asks for its address again.
            g_closed_online = g_settings["mcla_online_enable"] == "true";
            g_client.Silent();
        } else if (reopen && --reopen == 0) {
            g_client.Connect();
        }
    }
    std::this_thread::sleep_for(milliseconds(10));
}

void Run(int ms) {
    const auto until = std::chrono::steady_clock::now() + milliseconds(ms);
    while (std::chrono::steady_clock::now() < until) Frame();
}

// Long enough for any wait and for the new server to be judged.
void Settle() { Run(1200); }

constexpr const char* kOld = "192.0.2.1:31000";

// A game online on the old server, or offline.
void Start(bool online) {
    Settle();
    static std::vector<larecomp::online::ServerNames*> all;  // threads may still be using an earlier one
    all.push_back(new larecomp::online::ServerNames(AskNameServer, milliseconds(400), milliseconds(100)));
    g_names = all.back();
    g_settings = {{"mcla_online_enable", online ? "true" : "false"}, {"mcla_online_server", kOld}};
    g_client = {};
    g_silent.clear();
    if (online) g_client.Connect();
    g_link_request.store(0);
    g_link_applied.store(online ? 1 : 0);
    g_relay_settle.store(0);
    g_resets = g_chosen = g_choice_failed = g_waits = 0;
    g_client_gave_up.store(false);
    g_guest_thread = true;
    g_closed_online = false;
    g_saved_online = online;
    g_saved.clear();
    g_notices.clear();
    g_session = false;
}

bool Online() { return g_settings["mcla_online_enable"] == "true"; }

// The player is where they were, the game says so, and nothing was reset to get there.
void StayedOnTheOld(const std::string& when) {
    Check(g_client.address == "192.0.2.1", when + ": the client is on the old server");
    Check(g_settings["mcla_online_server"] == kOld, when + ": and the game says so");
    Check(Online() && SystemLinkOnlinePending() == 0 && SystemLinkOnlineConnected(), when + ": online as before");
    Check(SystemLinkMoveFailed(), when + ": the move is reported as failed");
    Check(g_saved.empty() && g_choice_failed == 1, when + ": nothing is saved and the old choice is back");
    Check(g_notices == std::vector<std::string>{"Could not change servers"}, when + ": and the player is told");
    Check(g_resets == 0, when + ": the sockets are never closed");
}

void ASlowName() {
    Start(true);
    Answers("slow.example", 900, "192.0.2.2");
    Check(SystemLinkRelayRequest("slow.example:31000"), "slow: the move is taken");
    Run(200);
    Check(SystemLinkOnlinePending() == 1 && g_resets == 0 && g_settings["mcla_online_server"] == kOld,
          "slow: still waiting, nothing reset or changed");
    Run(500);
    StayedOnTheOld("a name slower than the wait");
    Run(800);
    Check(g_resets == 0 && g_client.address == "192.0.2.1" && g_settings["mcla_online_server"] == kOld,
          "slow: the late answer moves nobody by itself");
}

void SlowerThanTheClientWaits() {
    Start(true);
    Answers("near.example", 250, "192.0.2.3");
    SystemLinkRelayRequest("near.example:31000");
    Settle();
    Check(g_client.address == "192.0.2.3" && g_settings["mcla_online_server"] == "near.example:31000",
          "within the wait: the client is on the server the game names");
    Check(Online() && !SystemLinkMoveFailed() && g_notices.empty() &&
              g_saved == std::vector<std::string>{"near.example:31000"},
          "within the wait: and the move is saved");
}

void ANameWithNoAddress() {
    Start(true);
    Answers("gone.example", 0, "");
    SystemLinkRelayRequest("gone.example:31000");
    Run(200);
    StayedOnTheOld("a name with no address");
}

void ALateAnswerWithAnotherAddress() {
    Start(true);
    Answers("moved.example", 600, "192.0.2.4");
    SystemLinkRelayRequest("moved.example:31000");
    Settle();
    Check(g_client.address == "192.0.2.1" && g_settings["mcla_online_server"] == kOld, "late: not moved");
    g_notices.clear();
    Check(SystemLinkRelayRequest("moved.example:31000"), "late: asked again");
    Settle();
    Check(g_client.address == "192.0.2.4" && g_settings["mcla_online_server"] == "moved.example:31000" &&
              !SystemLinkMoveFailed() && g_notices.empty(),
          "late: the second ask goes to the address the name answered");
}

void AThirdServerChosenMeanwhile() {
    // Given up on, then another one chosen.
    Start(true);
    Answers("second.example", 900, "192.0.2.5");
    SystemLinkRelayRequest("second.example:31000");
    Run(600);
    SystemLinkRelayRequest("192.0.2.6:31000");
    Run(900);
    Check(g_client.address == "192.0.2.6" && g_settings["mcla_online_server"] == "192.0.2.6:31000" &&
              g_saved == std::vector<std::string>{"192.0.2.6:31000"},
          "third: the late answer does not undo the server chosen since");

    // Online switched off while the name is waited for: that ends the move.
    Start(true);
    Answers("third.example", 250, "192.0.2.7");
    SystemLinkRelayRequest("third.example:31000");
    Run(100);
    SystemLinkOnlineRequest(false);
    Settle();
    Check(!Online() && g_settings["mcla_online_server"] == kOld && g_choice_failed == 1 && g_saved.empty() &&
              SystemLinkMoveFailed(),
          "third: switching off ends the move, and the move counts as failed");
    SystemLinkRelayRequest("192.0.2.6:31000");
    Settle();
    Check(Online() && g_client.address == "192.0.2.6" && g_settings["mcla_online_server"] == "192.0.2.6:31000",
          "third: and the server chosen next is the one used");
}

void AClientThatNeverGotTheAddress() {
    Start(true);
    g_client.busy = true;
    SystemLinkRelayRequest("192.0.2.8:31000");
    Settle();
    Check(g_client.address == "192.0.2.1" && g_settings["mcla_online_server"] == kOld && g_saved.empty() &&
              SystemLinkMoveFailed(),
          "a client left on the old server is not reported as moved");
}

void AFirstConnect() {
    Start(false);
    g_settings["mcla_online_server"] = "first.example:31000";
    Answers("first.example", 250, "192.0.2.9");
    SystemLinkOnlineRequest(true);
    Settle();
    Check(Online() && g_client.address == "192.0.2.9" && SystemLinkOnlineConnected() && g_notices.empty(),
          "first connect: a slow name does not switch online off");

    Start(false);
    g_settings["mcla_online_server"] = "never.example:31000";
    Answers("never.example", 900, "192.0.2.10");
    SystemLinkOnlineRequest(true);
    Settle();
    Check(!Online() && SystemLinkOnlinePending() == 0 && g_resets == 0 &&
              g_notices == std::vector<std::string>{"The server did not answer: online could not be switched on"},
          "first connect: the wait ends, with the message");

    Start(false);
    Answers("never.example", 900, "192.0.2.10");
    SystemLinkRelayRequest("never.example:31000");
    Settle();
    Check(!Online() && g_settings["mcla_online_server"] == kOld && SystemLinkOnlinePending() == 0 &&
              g_notices == std::vector<std::string>{"The server did not answer: online could not be switched on"},
          "a move from offline that fails leaves online off");
}

const std::vector<std::string> kSaidNoAnswer{"The server did not answer: online could not be switched on"};

// Offline, at rest, after at most this many waits and one reset.
void OfflineAtRest(const std::string& when, int waits) {
    Check(!Online() && SystemLinkOnlinePending() == 0 && !SystemLinkOnlineConnected(), when + ": offline");
    Check(g_waits == waits && g_resets == 1,
          when + ": " + std::to_string(g_waits) + " waits and " + std::to_string(g_resets) + " resets");
}

void AServerThatNeverAnswers() {
    // At boot: the game's first ask, well before the first net update.
    Start(true);
    g_silent = {kOld};
    g_link_applied.store(-1);
    g_client = {};
    g_client.Connect();
    std::this_thread::sleep_for(milliseconds(200));
    Settle();
    OfflineAtRest("silent at boot", 1);
    Check(g_notices == kSaidNoAnswer && SystemLinkClientGaveUp() && !g_closed_online,
          "silent at boot: said once, not the player's choice, no goodbye to nobody");

    // Switched on by hand.
    Start(false);
    g_silent = {kOld};
    SystemLinkOnlineRequest(true);
    Settle();
    Check(!Online() && SystemLinkOnlinePending() == 0 && g_waits == 1 && g_resets == 2,
          "silent, switched on by hand: one wait, then off again (" + std::to_string(g_waits) + " waits, " +
              std::to_string(g_resets) + " resets)");
    Check(g_notices == kSaidNoAnswer && SystemLinkClientGaveUp(), "silent, by hand: and the player is told");

    // Then another server is chosen: the client still waits for the old one once, and the move happens.
    g_notices.clear();
    g_waits = 0;
    std::this_thread::sleep_for(milliseconds(150));
    SystemLinkRelayRequest("192.0.2.6:31000");
    Settle();
    Check(Online() && g_client.address == "192.0.2.6" && g_settings["mcla_online_server"] == "192.0.2.6:31000" &&
              g_waits == 1 && g_notices.empty(),
          "leaving a silent server: the move happens (" + std::to_string(g_waits) + " waits)");
}

void ASwitchOffByHand() {
    Start(true);
    SystemLinkOnlineRequest(false);
    Settle();
    OfflineAtRest("off from the menu", 0);
    Check(g_closed_online && !SystemLinkClientGaveUp() && g_notices.empty(), "off from the menu: says goodbye");

    Start(true);
    g_guest_thread = false;
    larecomp::cvar::SetFlagByName("mcla_online_enable", "false");
    g_guest_thread = true;
    Settle();
    OfflineAtRest("off from F4", 0);
    Check(g_closed_online && !SystemLinkClientGaveUp() && g_notices.empty(), "off from F4: says goodbye");

    Start(false);
    Settle();
    Check(!Online() && g_resets == 0 && g_waits == 0 && g_notices.empty(), "starting offline: nothing happens");
}

void AMoveToASilentServer() {
    Start(true);
    g_silent = {"192.0.2.11:31000"};
    SystemLinkRelayRequest("192.0.2.11:31000");
    Settle();
    Check(Online() && SystemLinkOnlineConnected() && g_client.address == "192.0.2.1" &&
              g_settings["mcla_online_server"] == kOld && g_saved.empty() && SystemLinkMoveFailed(),
          "silent new server: back on the old one");
    Check(g_waits == 1 && g_notices.empty(), "silent new server: one wait, and no word that online is off");

    Start(false);
    g_silent = {"192.0.2.11:31000"};
    SystemLinkRelayRequest("192.0.2.11:31000");
    Settle();
    Check(!Online() && SystemLinkOnlinePending() == 0 && g_settings["mcla_online_server"] == kOld &&
              g_waits == 1 && g_notices == kSaidNoAnswer,
          "silent new server from offline: stays offline, told once");
}

// What larecomp.toml gets after a move that stays silent, and after a name that does not answer.
void AFailedMoveAndTheSavedChoice() {
    for (const bool online : {false, true}) {
        const std::string when = online ? "online, move to a silent server" : "offline, move to a silent server";
        Start(online);
        g_silent = {"192.0.2.11:31000"};
        SystemLinkRelayRequest("192.0.2.11:31000");
        Settle();
        Check(SystemLinkMoveFailed() && g_saved_online == online, when + ": the saved choice is as before");
    }
    // Saved on and offline, as after a client gave up: it stays on.
    Start(false);
    g_saved_online = true;
    g_silent = {"192.0.2.11:31000"};
    SystemLinkRelayRequest("192.0.2.11:31000");
    Settle();
    Check(!Online() && g_saved_online, "saved on but offline, move to a silent server: stays saved on");
    for (const bool saved : {false, true}) {
        Start(false);
        g_saved_online = saved;
        Answers("never.example", 900, "192.0.2.10");
        SystemLinkRelayRequest("never.example:31000");
        Settle();
        Check(!Online() && g_saved_online == saved && !SystemLinkClientGaveUp(),
              std::string("offline, move to a name that does not answer: saved ") + (saved ? "on" : "off") + " stays");
    }
}

// The server was changed while online (F4) to a silent one, then online is switched off: the client gives up while
// the sockets close.
void ASwitchOffTheClientGivesUpIn() {
    Start(true);
    g_silent = {"192.0.2.11:31000"};
    g_settings["mcla_online_server"] = "192.0.2.11:31000";
    g_saved_online = false;  // the menu holds its own choice before it asks
    SystemLinkOnlineRequest(false);
    Settle();
    OfflineAtRest("off from the menu after a change to a silent server", 1);
    Check(g_notices.empty() && !g_saved_online && !SystemLinkClientGaveUp(),
          "off from the menu after a change to a silent server: the player's switch off, nothing to tell");
}

// A move from offline that leaves the client on the old server is switched off by this file: that is no give-up,
// and the old server, which did answer, gets its goodbye.
void AMoveFromOfflineSwitchedOffAgain() {
    Start(true);
    g_saved_online = false;  // as the menu does before it asks
    SystemLinkOnlineRequest(false);
    Settle();
    g_client.busy = true;
    g_resets = 0;
    g_closed_online = false;
    SystemLinkRelayRequest("192.0.2.8:31000");
    Settle();
    Check(!Online() && SystemLinkMoveFailed() && !SystemLinkClientGaveUp() && g_closed_online && g_notices.empty() &&
              !g_saved_online,
          "offline, a move the client never got: switched off as the player's own, with a goodbye");
}

// The version of the server about to be spoken to is chosen before anything is reset.
void TheVersionIsChosenFirst() {
    const auto asked = [](const std::string& server) {
        return std::find(g_version_asked.begin(), g_version_asked.end(), server) != g_version_asked.end();
    };
    Start(true);
    g_version_asked.clear();
    g_version_ready = false;
    const auto before = larecomp::online::applied_versions;
    Answers("next.example", 0, "192.0.2.8");
    SystemLinkRelayRequest("next.example:31000");
    Run(300);
    Check(asked("next.example:31000") && g_resets == 0 && g_client.address == "192.0.2.1" &&
              g_settings["mcla_online_server"] == kOld,
          "version: a change of server waits for the new one's range");
    Check(larecomp::online::applied_versions == before, "version: no choice while waiting");
    g_cancel_on_answer = true;
    g_version_ready = true;
    Settle();
    Check(!g_cancel_on_answer && larecomp::online::applied_versions == before, "version: cancelled move publishes nothing");
    Start(true);
    Answers("next.example", 0, "192.0.2.8");
    SystemLinkRelayRequest("next.example:31000");
    Settle();
    Check(g_client.address == "192.0.2.8", "version: and goes on once it is known");
    g_version_asked.clear();
    const int applied = larecomp::online::applied_versions;
    g_net_updates.store(255);
    Frame();
    Check(g_version_asked.empty() && larecomp::online::applied_versions == applied,
          "version: leaving a room while connected does not query a new flow");

    Start(false);
    g_version_asked.clear();
    g_version_ready = false;
    SystemLinkOnlineRequest(true);
    Run(300);
    Check(asked(kOld) && g_resets == 0, "version: a switch on waits too");
    g_version_ready = true;
    Settle();
    Check(g_resets == 1 && Online(), "version: and then happens");

    const int forgotten = g_version_forgotten;
    SystemLinkOnlineRequest(false);
    Settle();
    Check(g_version_forgotten > forgotten, "version: a switch off forgets the choice");
    g_version_asked.clear();
    SystemLinkOnlineRequest(true);
    Settle();
    Check(asked(kOld) && Online(), "version: a reconnect asks again");
}

}  // namespace

int main() {
    ASlowName();
    SlowerThanTheClientWaits();
    ANameWithNoAddress();
    ALateAnswerWithAnotherAddress();
    AThirdServerChosenMeanwhile();
    AClientThatNeverGotTheAddress();
    AFirstConnect();
    AServerThatNeverAnswers();
    ASwitchOffByHand();
    AMoveToASilentServer();
    AFailedMoveAndTheSavedChoice();
    ASwitchOffTheClientGivesUpIn();
    AMoveFromOfflineSwitchedOffAgain();
    TheVersionIsChosenFirst();
    std::this_thread::sleep_for(milliseconds(1000));  // the last lookups
    std::printf("server switch: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
