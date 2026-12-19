#include "shortcut_lookup.h"
#include "shortcut_snapshot.h"

#include <cstdio>
#include <cstdlib>

namespace shortcut_lookup_test {

class Bindings final : public rex::SettingOwner {
public:
    Bindings() : SettingOwner("ui.bind") {}
    REX_SETTING(std::string, test_shortcut, "F1", "Test shortcut", rex::kDebugOnly);
    REX_SETTING(std::string, snapshot_shortcut, "F10", "Test snapshot", rex::kDebugOnly);
};

inline void run() {
    Bindings bindings;
    CHECK(REX_SETTINGS().Register(bindings));
    const auto check_snapshot = [&](std::string_view value, std::string_view layer) {
        const auto snapshot = mcla::ui::ShortcutSnapshot();
        const auto it = std::find_if(snapshot.begin(), snapshot.end(), [](const auto& item) {
            return item.setting == "ui.bind.snapshot_shortcut";
        });
        CHECK(it != snapshot.end());
        CHECK(it->value == value && it->default_value == "F10" && it->layer == layer);
    };
    check_snapshot("F10", "default");
    for (const auto& [layer, word, value] : {
             std::tuple{rex::SettingLayer::kTitle, "title", "F11"},
             std::tuple{rex::SettingLayer::kFile, "file", "F12"},
             std::tuple{rex::SettingLayer::kEnvironment, "environment", "F13"},
             std::tuple{rex::SettingLayer::kCommandLine, "command_line", "F14"},
             std::tuple{rex::SettingLayer::kRuntime, "runtime", "F15"},
             std::tuple{rex::SettingLayer::kLock, "lock", "F16"}}) {
        CHECK(bindings.snapshot_shortcut.SetText(layer, value));
        check_snapshot(value, word);
    }
    CHECK(mcla::ui::ShortcutLayer(static_cast<rex::SettingLayer>(255)) == "unknown");
    CHECK(larecomp::keyboard::KeyIsUiShortcut(static_cast<int>(rex::VirtualKey::kF1)));
    CHECK(!larecomp::keyboard::KeyIsUiShortcut(static_cast<int>(rex::VirtualKey::kF2)));
    CHECK(bindings.test_shortcut.SetText(rex::SettingLayer::kRuntime, "Ctrl+F2"));
    CHECK(!larecomp::keyboard::KeyIsUiShortcut(static_cast<int>(rex::VirtualKey::kF1)));
    CHECK(!larecomp::keyboard::KeyIsUiShortcut(static_cast<int>(rex::VirtualKey::kF2)));
    CHECK(mcla::ui::IsBoundKey(rex::VirtualKey::kF2, rex::KeyModifiers::kCtrl));
    CHECK(!larecomp::keyboard::KeyIsUiShortcut(0));
    REX_SETTINGS().Unregister(bindings);
    CHECK(!larecomp::keyboard::KeyIsUiShortcut(static_cast<int>(rex::VirtualKey::kF1)));
}

} // namespace shortcut_lookup_test
