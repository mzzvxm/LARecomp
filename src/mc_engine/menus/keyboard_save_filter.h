#pragma once

#include "mc_engine/input/key_bindings.h"

#include <array>
#include <string_view>

namespace larecomp::keyboard_menu {

inline constexpr std::array<const char*, 5> kViewSettings = {
    "kb_drive_camera_1_view", "kb_drive_camera_2_view", "kb_drive_camera_3_view",
    "kb_drive_camera_4_view", "kb_drive_camera_5_view"};

inline bool IsKeyboardSetting(std::string_view name) {
    for (const auto& action : bindings::actions())
        if (action.setting == name) return true;
    for (const char* view : kViewSettings)
        if (view == name) return true;
    return false;
}

inline auto KeyboardSettingExclusion(bool exclude) -> bool (*)(std::string_view) {
    return exclude ? &IsKeyboardSetting : nullptr;
}

}  // namespace larecomp::keyboard_menu
