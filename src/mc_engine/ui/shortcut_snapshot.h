#pragma once

#include "settings_ui/keyboard_availability.h"
#include <rex/settings_registry.h>

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace mcla::ui {

inline std::string_view ShortcutLayer(rex::SettingLayer layer) {
    switch (layer) {
    case rex::SettingLayer::kDefault: return "default";
    case rex::SettingLayer::kTitle: return "title";
    case rex::SettingLayer::kFile: return "file";
    case rex::SettingLayer::kEnvironment: return "environment";
    case rex::SettingLayer::kCommandLine: return "command_line";
    case rex::SettingLayer::kRuntime: return "runtime";
    case rex::SettingLayer::kLock: return "lock";
    }
    return "unknown";
}

inline std::vector<larecomp::settings_ui::ReservedBinding> ShortcutSnapshot() {
    std::vector<larecomp::settings_ui::ReservedBinding> result;
    for (const auto* setting : REX_SETTINGS().Enumerate("ui.bind")) {
        const auto entry = setting->GetEntry();
        result.push_back({setting->GetName(), entry.text, setting->GetDefaultText(),
                          std::string(ShortcutLayer(entry.layer))});
    }
    std::sort(result.begin(), result.end());
    return result;
}

} // namespace mcla::ui
