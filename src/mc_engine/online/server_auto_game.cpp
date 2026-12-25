#include "server_auto_game.h"

#ifndef REXGLUE_HAS_XEO3_TARGET

#include <atomic>
#include <cstdlib>
#include <sstream>
#include <vector>

#include <rex/platform/file.h>

#include "mc_engine/core/config_save.h"
#include "larecomp_log.h"
#include "profile/larecomp_profile_store.h"
#include "relay_info.h"
#include "server_alias.h"
#include "server_auto_control.h"
#include "settings/immortal.h"
#include "settings/larecomp_settings.h"
#include "system_link.h"

namespace larecomp::server_auto {
namespace {

constexpr const char* kServer = "mcla_online_server";
constexpr const char* kAuto = "mcla_online_auto";
constexpr const char* kLast = "mcla_online_auto_last";
constexpr const char* kMine = "server_browser_servers";

void Write(const std::vector<profiles::ConfigEdit>& edits) {
    if (!profiles::EditConfig(rex::platform::GetExecutableFolder() / "larecomp.toml", edits))
        LARECOMP_APP_WARN("[online] could not write the server choice to larecomp.toml");
}

class GameHost final : public Host {
 public:
    std::string Server() override {
        std::string host;
        uint16_t port = 0;
        relay_info::ConfiguredServer(host, port);
        return host + ":" + std::to_string(port);
    }
    bool OnlineLive() override {
        return larecomp::cvar::GetFlagByName("mcla_online_enable") == "true" || SystemLinkOnlinePending() > 0;
    }
    bool Connected() override { return SystemLinkOnlineConnected() && SystemLinkOnlinePending() == 0; }
    bool SessionUp() override { return SystemLinkSessionUp(); }
    void Hold(const std::string& address) override {
        SetCvarForScene(kServer, server_alias::DialAddress(address));
        LARECOMP_APP_INFO("[online] server for now: {}", address);
    }
    void Release() override { RestoreCvarForScene(kServer); }
    void Save(bool is_auto, bool default_server) override {
        const std::string in_use = Server();
        const std::string server = default_server ? AddressOf(Side::kUs) : in_use;
        larecomp::cvar::SetFlagByName(kAuto, is_auto ? "true" : "false");
        RestoreCvarForScene(kServer);
        larecomp::cvar::SetFlagByName(kServer, server_alias::DialAddress(server));
        // While online the game still says which server it is connected to; a save writes the new one.
        if (OnlineLive() && in_use != server) SetCvarForScene(kServer, server_alias::DialAddress(in_use));
        Write({{kAuto, std::string(is_auto ? "true" : "false")}, {kServer, profiles::QuoteTomlString(server)}});
    }
    void Keep(const std::string& address) override {
        std::string list = larecomp::cvar::GetFlagByName(kMine);
        std::stringstream entries(list);
        for (std::string one; std::getline(entries, one, ',');)
            if (server_alias::ShownAddress(one) == address) return;
        list += (list.empty() ? "" : ",") + address;
        larecomp::cvar::SetFlagByName(kMine, list);
        Write({{kMine, profiles::QuoteTomlString(list)}});
    }
    void SavePick(Side side) override {
        const std::string value = side == Side::kEurope ? "europe" : "us";
        larecomp::cvar::SetFlagByName(kLast, value);
        Write({{kLast, profiles::QuoteTomlString(value)}});
    }
};

void Ask(Side side, const std::function<void(const Answer&)>& tell) {
    const std::string host = HostOf(side);
    if (host.empty()) return;
    Probe(host, kRelayPort, [&](const Answer& a) {
        tell(a);
        LARECOMP_APP_DEBUG("[online] {}: answered {}, {} ms, {} players", host, a.answered, a.ping_ms, a.players);
    });
}

std::atomic<Control*> g_control{nullptr};

Control* Get() { return g_control.load(std::memory_order_acquire); }

}  // namespace

void StartForGame() {
    if (Get()) return;
    Saved saved;
    if (larecomp::cvar::GetFlagSource(kAuto) != larecomp::cvar::Source::kDefault)
        saved.is_auto = larecomp::cvar::GetFlagByName(kAuto) == "true";
    const larecomp::cvar::Source from = larecomp::cvar::GetFlagSource(kServer);
    if (from != larecomp::cvar::Source::kDefault)
        saved.server = server_alias::ShownAddress(larecomp::cvar::GetFlagByName(kServer));
    saved.fixed = from == larecomp::cvar::Source::kCommandLine || from == larecomp::cvar::Source::kEnvironment ||
                  !larecomp::cvar::GetFlagByName("join_server").empty();
    saved.online = larecomp::cvar::GetFlagByName("mcla_online_enable") == "true";
    saved.port = std::atoi(larecomp::cvar::GetFlagByName("mcla_online_port").c_str());
    saved.last = larecomp::cvar::GetFlagByName(kLast) == "europe" ? Side::kEurope : Side::kUs;
    static Control& control = larecomp::Leak<Control>(*new GameHost, Watcher::Ask(Ask));
    control.Start(saved);
    g_control.store(&control, std::memory_order_release);
    LARECOMP_APP_INFO("[online] server choice: {}", control.Auto() ? "automatic (closest)" : "the player's own");
}

void BeforeOnline() {
    if (Control* c = Get()) c->BeforeOnline();
}

void GameTick() {
    Control* c = Get();
    if (!c) return;
    // The setting changed in the F4 overlay.
    static std::string seen = larecomp::cvar::GetFlagByName(kAuto);  // game thread only
    if (const std::string now = larecomp::cvar::GetFlagByName(kAuto); now != seen) {
        seen = now;
        if ((now == "true") != c->Auto()) c->SetAuto(now == "true");
    }
    c->Tick();
}

std::optional<std::string> QuickMatch() {
    Control* c = Get();
    return c ? c->QuickMatch() : std::nullopt;
}

void MenuShown() {
    if (Control* c = Get()) c->MenuShown();
}

void BrowserShown() {
    if (Control* c = Get()) c->Refresh(Control::kStaleMs);
}

std::optional<std::string> OtherOfficial() {
    Control* c = Get();
    return c ? c->OtherOfficial() : std::nullopt;
}

void Visiting() {
    if (Control* c = Get()) c->Visiting();
}

bool ChooseServer() {
    Control* c = Get();
    if (!c) return false;
    const bool was_auto = c->Auto();
    c->Choose();
    return was_auto;
}

void ChoiceFailed(bool was_auto) {
    if (Control* c = Get(); c && was_auto) c->Resume();
}

bool Auto() {
    Control* c = Get();
    return c && c->Auto();
}

void SetAuto(bool on) {
    if (Control* c = Get()) c->SetAuto(on);
}

std::string Label() {
    Control* c = Get();
    return c ? c->Label() : std::string();
}

}  // namespace larecomp::server_auto

#endif  // REXGLUE_HAS_XEO3_TARGET
