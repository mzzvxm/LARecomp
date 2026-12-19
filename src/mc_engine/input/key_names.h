#pragma once

#include <string>
#include <utility>
#include <vector>

namespace larecomp::bindings {

struct KeyName {
    std::string name;
    int id;
    std::string canonical;
    bool case_insensitive;
};

// These are the names accepted by the keyboard mapper. IDs are its key-latch
// identities; the wheel intentionally uses the mapper's mouse IDs, not the
// SDK's independent virtual-key constants.
inline std::vector<KeyName> key_names() {
    std::vector<KeyName> names;
    const auto key = [&](std::string name, int id, std::string canonical = {}, bool insensitive = false) {
        if (canonical.empty()) canonical = name;
        names.push_back({std::move(name), id, std::move(canonical), insensitive});
    };
    for (int i = 1; i <= 24; ++i) key("F" + std::to_string(i), 0x6f + i);
    for (char c = 'A'; c <= 'Z'; ++c) key(std::string(1, c), c);
    for (char c = '0'; c <= '9'; ++c) key(std::string(1, c), c);
    for (int i = 0; i <= 9; ++i) key("Numpad" + std::to_string(i), 0x60 + i);
    key("Backtick", 0xc0); key("Minus", 0xbd); key("Plus", 0xbb); key("Comma", 0xbc);
    key("Period", 0xbe); key("Semicolon", 0xba); key("Slash", 0xbf); key("Backslash", 0xdc);
    key("LBracket", 0xdb); key("RBracket", 0xdd); key("Quote", 0xde);
    key("Escape", 0x1b); key("Return", 0x0d); key("Space", 0x20); key("Tab", 0x09);
    key("Backspace", 0x08); key("Delete", 0x2e); key("Insert", 0x2d); key("Home", 0x24);
    key("End", 0x23); key("PageUp", 0x21); key("PageDown", 0x22);
    key("Left", 0x25); key("Up", 0x26); key("Right", 0x27); key("Down", 0x28);
    key("Shift", 0x10); key("Control", 0x11); key("Alt", 0x12);
    key("NumpadEnter", 0x0d, "Return"); key("NumpadPlus", 0x6b); key("NumpadMinus", 0x6d);
    key("NumpadStar", 0x6a); key("NumpadSlash", 0x6f); key("PrintScreen", 0x2c);
    key("Pause", 0x13); key("CapsLock", 0x14); key("NumLock", 0x90); key("ScrollLock", 0x91);
    struct Mouse { const char* canonical; int id; const char* aliases[4]; };
    constexpr Mouse mouse[] = {
        {"LMB", 1, {"LButton", "Mouse1", nullptr, nullptr}},
        {"RMB", 2, {"RButton", "Mouse2", nullptr, nullptr}},
        {"MMB", 4, {"MButton", "Mouse3", nullptr, nullptr}},
        {"MB4", 5, {"XButton1", "X1", "Mouse4", nullptr}},
        {"MB5", 6, {"XButton2", "X2", "Mouse5", nullptr}},
        {"WheelUp", 7, {"MouseWheelUp", nullptr, nullptr, nullptr}},
        {"WheelDown", 10, {"MouseWheelDown", nullptr, nullptr, nullptr}},
    };
    for (const auto& m : mouse) {
        key(m.canonical, m.id, m.canonical, true);
        for (const char* alias : m.aliases) if (alias) key(alias, m.id, m.canonical, true);
    }
    return names;
}

} // namespace larecomp::bindings
