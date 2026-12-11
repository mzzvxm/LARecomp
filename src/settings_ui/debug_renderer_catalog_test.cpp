#include "mc_engine/menus/debug_menu_pages.h"
#include "settings_ui/export.h"

#include <cstdio>
#include <string>
#include <vector>

int main() {
    using namespace larecomp::settings_ui;
    int count = 0;
    const auto* rows = mcla_menu::DebugRenderingRows(count);
    toml::table settings;
    for (int i = 0; i < count; ++i) {
        if (rows[i].cvar && !settings.contains(rows[i].cvar)) {
            settings.insert(rows[i].cvar, toml::table{{"type", "string"}, {"default", ""}, {"life", "live"}});
        }
    }
    const Menu menu{"debug", "Rendering", "RENDERING", nullptr, true,
                    std::vector<mcla_menu::ItemDef>(rows, rows + count)};
    const auto json = Json(BuildDocument(std::move(settings), std::span(&menu, 1), {}));
    const bool renderer = json.find("PM_RxDbgRenderer") != std::string::npos;
    const bool other_row = json.find("PM_RxDbgXeVsync") != std::string::npos;
#if defined(LARECOMP_MAC_NATIVE_ONLY)
    constexpr bool expected = false;
#else
    constexpr bool expected = true;
#endif
    if (!other_row || renderer != expected) {
        std::printf("FAIL: catalog renderer=%d expected=%d, control row=%d\n", renderer, expected, other_row);
        return 1;
    }
    std::printf("PASS: catalog renderer=%d, control row present\n", renderer);
    return 0;
}
