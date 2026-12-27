// Sampled before the guest starts: the SDK's own switch-off happens inside
// the guest's first XNetGetTitleXnAddr, so any later read could already be the
// flipped value. What is held is larecomp.toml's line, not the boot value: a
// --mcla_online_enable on the command line decides this run only, and must
// not end up written into the file.
void InitOnlineSettings() {
    if (!larecomp::cvar::GetFlagInfo(kOnlineEnableCvar)) return;
    larecomp::server_alias::StartForGame();
    larecomp::server_auto::StartForGame();

    bool on = larecomp::cvar::GetFlagByName(kOnlineEnableCvar) == "true";
    if (on) {
        larecomp::server_auto::BeforeOnline();  // the automatic choice, before anything asks for the server
        std::string host;
        uint16_t port = 0;
        larecomp::relay_info::ConfiguredServer(host, port);
        // A name is looked up on a thread of its own and only waited for here. The game is not running yet, so
        // the online client finds the answer there when it first connects.
        std::string number;
        const char* message = nullptr;
        if (!larecomp::online::AwaitServerAddress(host, &number)) {
            message = "The server did not answer: online could not be switched on";
        } else {
            const larecomp::online_version::Range range = larecomp::relay_info::CachedQueryRange(number, port, 400);
            // The version is said from the client's first word to this server.
            larecomp::online::ChooseVersion(host, port, range);
            if (const larecomp::online_version::PreflightResult refusal = larecomp::online_version::PreflightForRange(range))
                message = refusal.message;
        }
        if (message) {
            MC_WARN("[online] boot online refused for {}:{}: {}", host, port, message);
            larecomp::OnlineToastNotice(message);
            larecomp::cvar::SetFlagByName(kOnlineEnableCvar, "false");
            on = false;
        }
    }
    g_online_boot.store(on ? 1 : 0, std::memory_order_relaxed);
    if (TomlLineValue(ConfigPath(), kOnlineEnableCvar) == "true")
        SetDeferred(kOnlineEnableCvar, "true");

    // The F4 overlay's row stays Live: a change there is held for
    // larecomp.toml and handed to system_link.cpp, exactly like the checkbox,
    // instead of being the bare flip that left the game half online. Reading
    // settings and holding the deferred value are allowed in a change
    // function; on a cold range cache the version query runs on a background
    // thread and the tick switches on only when it answers.
    larecomp::cvar::RegisterChangeCallback(
        kOnlineEnableCvar, [](std::string_view, std::string_view value) {
            if (SystemLinkOnlineSettingCvar()) return;
            const bool on = value == "true";
            const larecomp::online_version::OnlineCvarDecision decision =
                larecomp::online_version::DecideOnlineCvarChange(
                    g_setting_online_cvar.load(std::memory_order_acquire),
                    g_online_cvar_reset.load(std::memory_order_acquire), on,
                    g_online_switch.check.checking());
            if (decision.clear_reset) g_online_cvar_reset.store(false, std::memory_order_release);
            switch (decision.action) {
            case larecomp::online_version::OnlineCvarAction::kIgnore:
                return;
            case larecomp::online_version::OnlineCvarAction::kCancelPendingOff: {
                {
                    std::lock_guard<std::mutex> lk(g_online_switch.mutex);
                    g_online_switch.check.Cancel();
                }
                SetDeferred(kOnlineEnableCvar, "false");
                MC_INFO("[online] F4 ONLINE off while checking: version check cancelled");
                return;
            }
            case larecomp::online_version::OnlineCvarAction::kOff:
                SystemLinkOnlineRequest(false);
                // A client that gave up is not the player's choice: the next start tries online again.
                if (!SystemLinkClientGaveUp()) SetDeferred(kOnlineEnableCvar, "false");
                return;
            case larecomp::online_version::OnlineCvarAction::kOn:
                break;
            }
            {
                if (g_online_switch.check.checking()) return;
                std::string host;
                uint16_t port = 0;
                larecomp::relay_info::ConfiguredServer(host, port);
                larecomp::online_version::Range cached;
                if (larecomp::relay_info::LookupCachedRange(host, port, &cached)) {
                    const larecomp::online_version::PreflightResult refusal =
                        larecomp::online_version::PreflightForRange(cached);
                    if (refusal) {
                        OnlineSwitchRefused(refusal.message, true);
                        return;
                    }
                } else {
                    StartOnlineSwitchCheck(host, port, true);
                    return;
                }
            }
            SetDeferred(kOnlineEnableCvar, "true");
            SystemLinkOnlineRequest(true);
        });

    MC_INFO("[online] booted {}; switched from SYSTEM LINK > ONLINE in the pause menu "
            "or from F4", on ? "online" : "offline");
}
// The ONLINE row goes at the end of the SYSTEM LINK menu, once, the first
// time the pause menu comes up.
void EnsureLanOnlineItems() {
    if (g_online_boot.load(std::memory_order_relaxed) < 0) return;
    if (g_lan_items_added.exchange(true)) return;

    const uint32_t engine = GetEnginePtr();
    const uint32_t name = engine ? AllocGuestString(kLanMenuName) : 0;
    const uint32_t lan = name ? CallGuestFn2(kFindStateByNameFn, engine, name) : 0;
    if (!lan) {
        MC_WARN("[online] no '{}' state: the SYSTEM LINK menu gets no ONLINE row",
                kLanMenuName);
        return;
    }
    const auto new_state = [](const char* key) { return CreateNewMenuState(key); };
    const auto set_text = [](const char* key, const char* text) { EnsureStringTableText(key, text); };
    const auto append = [](uint32_t parent, uint32_t child) { GuestAppendMenuItem(parent, child); };
    const mcla_menu::OnlineMenuIds ids = mcla_menu::AddSystemLinkRows(lan, new_state, set_text, append);
    if (!ids.online) return;
    g_lan_online.store(ids.online, std::memory_order_relaxed);
    g_lan_browser.store(ids.browser, std::memory_order_relaxed);
    g_lan_friends.store(ids.friends, std::memory_order_relaxed);
    g_lan_state.store(lan, std::memory_order_relaxed);
    MC_INFO("[online] ONLINE row added to the SYSTEM LINK menu ('{}' 0x{:08X})", kLanMenuName, lan);

    const uint32_t live_name = AllocGuestString(kLiveMenuName);
    const uint32_t live = live_name ? CallGuestFn2(kFindStateByNameFn, engine, live_name) : 0;
    if (!live) {
        MC_WARN("[online] no '{}' state: the XBOX LIVE menu gets no SERVER BROWSER row",
                kLiveMenuName);
        return;
    }
    const mcla_menu::OnlineMenuIds live_ids = mcla_menu::AddLiveRows(live, new_state, set_text, append);
    g_live_browser.store(live_ids.browser, std::memory_order_relaxed);
    g_live_friends.store(live_ids.friends, std::memory_order_relaxed);
    if (live_ids.browser) {
        g_live_state.store(live, std::memory_order_relaxed);
        MC_INFO("[online] SERVER BROWSER rows added (SYSTEM LINK, XBOX LIVE 0x{:08X})", live);
    }
}
