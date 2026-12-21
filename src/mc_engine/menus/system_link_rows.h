#pragma once
// Rows online play adds to the SYSTEM LINK and XBOX LIVE menus (pause_menu.cpp).
#include <cstdint>
namespace mcla_menu {
inline constexpr const char* kOnlineRowKey = "PM_RxLanOnline";
inline constexpr const char* kOnlineRowLabel = "ONLINE";
inline constexpr const char* kLanBrowserKey = "PM_RxServerBrowserLan";
inline constexpr const char* kLiveBrowserKey = "PM_RxServerBrowserLive";
inline constexpr const char* kBrowserRowLabel = "SERVER BROWSER";
inline constexpr const char* kLanFriendsKey = "PM_RxFriendsLan";
inline constexpr const char* kLiveFriendsKey = "PM_RxFriendsLive";
inline constexpr const char* kFriendsRowLabel = "FRIENDS";
// Fillmenu draws checkboxMC[] for type 4, ticked when select is 1.
inline constexpr int kOnlineElementType = 4;
inline constexpr int OnlineElementSelect(bool checked) { return checked ? 1 : 0; }
struct OnlineMenuIds {
    uint32_t online = 0;
    uint32_t browser = 0;
    uint32_t friends = 0;
};
template <typename NewState, typename SetText, typename Append>
OnlineMenuIds AddSystemLinkRows(uint32_t lan, NewState new_state, SetText set_text, Append append) {
    OnlineMenuIds ids;
    const uint32_t online = new_state(kOnlineRowKey);
    if (!online) return ids;
    set_text(kOnlineRowKey, kOnlineRowLabel);
    append(lan, online);
    ids.online = online;
    if (const uint32_t browser = new_state(kLanBrowserKey)) {
        set_text(kLanBrowserKey, kBrowserRowLabel);
        append(lan, browser);
        ids.browser = browser;
    }
    if (const uint32_t friends = new_state(kLanFriendsKey)) {
        set_text(kLanFriendsKey, kFriendsRowLabel);
        append(lan, friends);
        ids.friends = friends;
    }
    return ids;
}
template <typename NewState, typename SetText, typename Append>
OnlineMenuIds AddLiveRows(uint32_t live, NewState new_state, SetText set_text, Append append) {
    OnlineMenuIds ids;
    if (const uint32_t browser = new_state(kLiveBrowserKey)) {
        set_text(kLiveBrowserKey, kBrowserRowLabel);
        append(live, browser);
        ids.browser = browser;
        if (const uint32_t friends = new_state(kLiveFriendsKey)) {
            set_text(kLiveFriendsKey, kFriendsRowLabel);
            append(live, friends);
            ids.friends = friends;
        }
    }
    return ids;
}
}  // namespace mcla_menu
