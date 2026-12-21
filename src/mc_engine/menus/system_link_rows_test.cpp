// The rows online play adds to the SYSTEM LINK and XBOX LIVE menus (system_link_rows.h).
#include "system_link_rows.h"
#include <cstdio>
#include <map>
#include <string>
#include <vector>
namespace {
int g_checks = 0, g_failed = 0;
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
int main() {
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
