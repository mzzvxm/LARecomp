// The online switch and the change of server, both made by a network reset. Part of system_link.cpp, which
// includes it; a host test includes it too.

namespace {

constexpr const char* kOnlineCvar = "mcla_online_enable";
constexpr const char* kServerCvar = "mcla_online_server";
// Net updates after the sockets closed before the new relay is judged: they
// reopen two updates later and the SDK has given up on a silent server by then.
constexpr uint32_t kRelaySettleUpdates = 30;

enum LinkRequest : int {
    kLinkNone,
    kLinkOnline,       // reset the network with online on
    kLinkOffline,      // close the sockets while still online
    kLinkOfflineFlip,  // sockets closed: switch the cvar off before they reopen
    kLinkRelay,        // close the sockets to change the relay
    kLinkRelayFlip,    // sockets closed: change the server before they reopen
};

std::atomic<int> g_link_request{kLinkNone};
// Net updates seen (Hook_NetLinkWhileUp) and the count when the last request
// came in. A switch on is taken two updates later: the wait for the server
// freezes the game in that update, and the menu's CONNECTING frame has to be
// on screen first.
std::atomic<uint32_t> g_net_updates{0};
std::atomic<uint32_t> g_request_update{0};
// What the game's sockets were last set up with: -1 = not known yet, 0 =
// offline, 1 = online.
std::atomic<int> g_link_applied{-1};
// Set while this file writes the cvar itself, so the change callback in
// pause_menu.cpp does not take that for the player's own switch.
thread_local bool t_setting_cvar = false;
// A change of relay: the addresses, whether the game was online before it, and
// the net update the new one went in at (0 = none to judge). Apart from
// g_link_request, which the SDK's own switch-off overwrites.
std::mutex g_relay_mutex;
std::string g_relay_next;
std::string g_relay_previous;
bool g_relay_was_online = false;
bool g_relay_for_now = false;  // not written down, whether the server answers or not
bool g_relay_was_auto = false;
std::atomic<uint32_t> g_relay_settle{0};

bool OnlineLive() { return larecomp::cvar::GetFlagByName(kOnlineCvar) == "true"; }

void SetOnlineCvar(bool on) {
    t_setting_cvar = true;
    larecomp::cvar::SetFlagByName(kOnlineCvar, on ? "true" : "false");
    t_setting_cvar = false;
}

// Unknown until the first switch says otherwise: by the time anything asks,
// the boot (and the SDK's own switch-off, if the server was down) is done, so
// the cvar is what the sockets were opened with.
int Applied() {
    int a = g_link_applied.load();
    if (a < 0) {
        a = OnlineLive() ? 1 : 0;
        g_link_applied.store(a);
    }
    return a;
}

void SetServer(const std::string& address, bool for_now) {
    if (for_now)
        larecomp::SetCvarForScene(kServerCvar, larecomp::server_alias::DialAddress(address));
    else
        larecomp::cvar::SetFlagByName(kServerCvar, address);
}

// The new relay has had its time: keep it, or go back to the one before.
void JudgeRelay() {
    std::string next, previous;
    bool was_online = false, for_now = false, was_auto = false;
    {
        std::lock_guard<std::mutex> lock(g_relay_mutex);
        next = g_relay_next;
        previous = g_relay_previous;
        was_online = g_relay_was_online;
        for_now = g_relay_for_now;
        was_auto = g_relay_was_auto;
    }
    if (OnlineLive() && for_now) {
        LARECOMP_APP_INFO("[online] on {} for now", larecomp::server_alias::ShownAddress(next));
        return;
    }
    if (OnlineLive()) {
        std::vector<larecomp::profiles::ConfigEdit> edits;
        edits.push_back({kServerCvar, larecomp::profiles::QuoteTomlString(larecomp::server_alias::ShownAddress(next))});
        edits.push_back({kOnlineCvar, "true"});
        larecomp::cvar::SetFlagByName("mcla_online_auto", "false");
        edits.push_back({"mcla_online_auto", "false"});
        if (!larecomp::profiles::EditConfig(rex::platform::GetExecutableFolder() / "larecomp.toml", edits))
            LARECOMP_APP_WARN("[online] could not write the new server to larecomp.toml");
        LARECOMP_APP_INFO("[online] now on {}", larecomp::server_alias::ShownAddress(next));
        return;
    }
    LARECOMP_APP_WARN("[online] {} did not answer; back to {}", next, previous);
    SetServer(previous, for_now);
    if (!for_now) larecomp::server_auto::ChoiceFailed(was_auto);
    if (!was_online) return;
    // Not flagged as this file's own write: pause_menu.cpp holds it again.
    larecomp::cvar::SetFlagByName(kOnlineCvar, "true");
    g_link_applied.store(0);
    SystemLinkOnlineRequest(true);
}

}  // namespace

bool SystemLinkRelayRequest(const std::string& address, bool for_now) {
    if (address.empty() || SystemLinkSessionUp() || SystemLinkOnlinePending() != 0) return false;
    const bool was_online = SystemLinkOnlineConnected();
    // Before the server in use is read: a server held for now is let go of first.
    const bool was_auto = !for_now && larecomp::server_auto::ChooseServer();
    {
        std::lock_guard<std::mutex> lock(g_relay_mutex);
        g_relay_next = address;
        g_relay_previous = larecomp::cvar::GetFlagByName(kServerCvar);
        g_relay_was_online = was_online;
        g_relay_for_now = for_now;
        g_relay_was_auto = was_auto;
    }
    // Before the request is queued: the change callback queues a plain switch on.
    if (!was_online) larecomp::cvar::SetFlagByName(kOnlineCvar, "true");
    g_request_update.store(g_net_updates.load());
    g_link_request.store(kLinkRelay);
    LARECOMP_APP_INFO("[online] server {} requested: the network resets on the next update", address);
    return true;
}

void SystemLinkOnlineRequest(bool on) {
    // A request is always a flip of what is set up now; the first one is
    // also how that becomes known if the overlay changed the cvar first.
    int unknown = -1;
    g_link_applied.compare_exchange_strong(unknown, on ? 0 : 1);
    g_request_update.store(g_net_updates.load());
    g_link_request.store(on ? kLinkOnline : kLinkOffline);
    LARECOMP_APP_INFO("[online] switch {} requested: the network resets on the next update",
                      on ? "on" : "off");
}

void SystemLinkOnlineLatchOffline() {
    int unknown = -1;
    g_link_applied.compare_exchange_strong(unknown, 0);
}

int SystemLinkOnlinePending() {
    if (g_relay_settle.load() != 0) return 1;
    switch (g_link_request.load()) {
    case kLinkRelay:
    case kLinkRelayFlip:
    case kLinkOnline:      return 1;
    case kLinkOffline:
    case kLinkOfflineFlip: return -1;
    default:               return 0;
    }
}

bool SystemLinkOnlineConnected() { return OnlineLive() && Applied() == 1; }

bool SystemLinkOnlineSettingCvar() { return t_setting_cvar; }

// 0x82500FC8 in sub_82500F98, reached while the net hardware is up (state !=
// 0), right after `bl sub_8244A680`: r3 is XNetGetEthernetLinkStatus. A zero
// here is the game's own cable-unplugged path -- sub_82500EA0 drops the state
// to 0 and sub_824FB560 closes every socket in this same update.
void Hook_NetLinkWhileUp(PPCRegister& r3) {
    const uint32_t update = g_net_updates.fetch_add(1) + 1;
    const uint32_t settle = g_relay_settle.load();
    if (settle != 0 && update - settle >= kRelaySettleUpdates) {
        g_relay_settle.store(0);
        JudgeRelay();
    }
    int req = g_link_request.load();
    if (req == kLinkRelay) {
        // As for a switch on: the menu's frame first, the wait for the server after.
        if (update - g_request_update.load() < 2) return;
        if (!g_link_request.compare_exchange_strong(req, kLinkRelayFlip)) return;
        if (!OnlineLive()) SetOnlineCvar(true);
        r3.u64 = 0;
        LARECOMP_APP_INFO("[online] network reset (server): sockets close now");
        return;
    }
    if (req != kLinkOnline && req != kLinkOffline) return;
    const bool on = req == kLinkOnline;
    if (on && update - g_request_update.load() < 2) return;
    auto* mem = Mem();
    if (!mem) return;

    const bool live = OnlineLive();
    // Already the way it was asked for: nothing to reset.
    const bool done = on ? (live && Applied() == 1) : (!live && Applied() == 0);
    // Taken with a compare: a newer request from the overlay's thread stays
    // queued for the next update instead of being dropped.
    if (!g_link_request.compare_exchange_strong(
            req, done ? kLinkNone : (on ? kLinkNone : kLinkOfflineFlip)))
        return;
    if (done) return;

    // Going online: the automatic choice is made now, and a move made for one search ends.
    if (on) larecomp::server_auto::BeforeOnline();
    if (!live) SetOnlineCvar(true);
    if (on) {
        RefreshLocalPlayers(mem);
        g_link_applied.store(1);
    }
    r3.u64 = 0;
    LARECOMP_APP_INFO("[online] network reset ({}): sockets close now and reopen two updates later",
                      on ? "on" : "off");
}

// 0x82500FEC in sub_82500F98, reached while the net hardware is down (state
// 0), right after the second `bl sub_8244A680`. Every socket is closed at this
// point and this update brings the link back, so this is where online goes
// off: the reopen two updates later binds with it off, and the player records
// are rebuilt from the offline address.
void Hook_NetLinkWhileDown(PPCRegister& r3) {
    (void)r3;
    int relay = kLinkRelayFlip;
    if (g_link_request.compare_exchange_strong(relay, kLinkNone)) {
        auto* mem = Mem();
        if (!mem) return;
        std::string next;
        bool for_now = false;
        {
            std::lock_guard<std::mutex> lock(g_relay_mutex);
            next = g_relay_next;
            for_now = g_relay_for_now;
        }
        g_relay_settle.store(g_net_updates.load() + 1);
        SetServer(next, for_now);
        g_link_applied.store(1);
        RefreshLocalPlayers(mem);
        return;
    }
    int expected = kLinkOfflineFlip;
    if (!g_link_request.compare_exchange_strong(expected, kLinkNone)) return;
    auto* mem = Mem();
    if (!mem) return;

    SetOnlineCvar(false);
    RefreshLocalPlayers(mem);
    g_link_applied.store(0);
    LARECOMP_APP_INFO("[online] switched off; sockets reopen offline");
}
