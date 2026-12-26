#pragma once
// LARecomp settings declared through REX_SETTING.
// All setting owners share the scope "larecomp". Members retain
// the names players know, so `larecomp.<name>` is the full name and `<name>` stays an alias (RegisterAll).

#include <string>

#include <rex/setting.h>
#include <rex/types.h>
#include "settings/immortal.h"

namespace larecomp::settings {

class InputKeyboardMenusSettings final : public rex::SettingOwner {
 public:
  InputKeyboardMenusSettings() : SettingOwner("larecomp") {}

  // ── Menus (the FlashNavigator mapper). Comma separated key names, the same names
  // as keybind_* ("Return", "Escape", "Space", "PageUp", "F5", "Semicolon" ...).
  // A combination such as Shift+Up counts as its last key.
  REX_SETTING(std::string, kb_ui_accept, "Return,Space", "Menus: A / accept");

  REX_SETTING(std::string, kb_ui_back, "Escape,Backspace", "Menus: B / back");

  REX_SETTING(std::string, kb_ui_down, "Down,S", "Menus: down");

  REX_SETTING(std::string, kb_ui_lb, "Q", "Menus: LB (previous tab)");

  REX_SETTING(std::string, kb_ui_left, "Left,A", "Menus: left");

  REX_SETTING(std::string, kb_ui_ls, "M", "Menus: press the left stick (the vinyl editor's MARK/UNMARK)");

  REX_SETTING(std::string, kb_ui_lt, "PageUp", "Menus: LT");

  REX_SETTING(std::string, kb_ui_rb, "E", "Menus: RB (next tab)");

  REX_SETTING(std::string, kb_ui_right, "Right,D", "Menus: right");

  REX_SETTING(std::string, kb_ui_rt, "PageDown", "Menus: RT");

  REX_SETTING(std::string, kb_ui_select, "Tab", "Menus: the Back/Select button (GPS, map). Start has no key here on purpose.");

  REX_SETTING(bool, kb_vinyl_keys, true, "While a vinyl is edited the menu direction keys are the left stick and the page keys and the wheel raise and lower the camera. Off = the keys as in any menu.", rex::kDebugOnly);
  REX_SETTING(std::string, kb_ui_start, "Return,Escape", "Start: opens the pause menu on the road and answers \"PRESS START\" on the title screen. "
    "It is Start only while NO menu is open: with a menu up these keys are accept/back and "
    "nothing else, which is what keeps Enter from being accept and Start at once. A key held "
    "when a menu closes stays off until released, so the Enter that picks CONTINUE cannot "
    "reopen the pause menu.");

  REX_SETTING(std::string, kb_ui_up, "Up,W", "Menus: up");

  REX_SETTING(std::string, kb_ui_x, "X", "Menus: X");

  REX_SETTING(std::string, kb_ui_y, "Y", "Menus: Y");

};

inline larecomp::StaticImmortal<InputKeyboardMenusSettings> g_input_keyboard_menus_storage;
inline constexpr InputKeyboardMenusSettings& g_input_keyboard_menus = g_input_keyboard_menus_storage.value;

constinit inline auto& kb_ui_accept = g_input_keyboard_menus.kb_ui_accept;
constinit inline auto& kb_ui_back = g_input_keyboard_menus.kb_ui_back;
constinit inline auto& kb_ui_down = g_input_keyboard_menus.kb_ui_down;
constinit inline auto& kb_ui_lb = g_input_keyboard_menus.kb_ui_lb;
constinit inline auto& kb_ui_left = g_input_keyboard_menus.kb_ui_left;
constinit inline auto& kb_ui_ls = g_input_keyboard_menus.kb_ui_ls;
constinit inline auto& kb_ui_lt = g_input_keyboard_menus.kb_ui_lt;
constinit inline auto& kb_ui_rb = g_input_keyboard_menus.kb_ui_rb;
constinit inline auto& kb_ui_right = g_input_keyboard_menus.kb_ui_right;
constinit inline auto& kb_ui_rt = g_input_keyboard_menus.kb_ui_rt;
constinit inline auto& kb_ui_select = g_input_keyboard_menus.kb_ui_select;
constinit inline auto& kb_vinyl_keys = g_input_keyboard_menus.kb_vinyl_keys;
constinit inline auto& kb_ui_start = g_input_keyboard_menus.kb_ui_start;
constinit inline auto& kb_ui_up = g_input_keyboard_menus.kb_ui_up;
constinit inline auto& kb_ui_x = g_input_keyboard_menus.kb_ui_x;
constinit inline auto& kb_ui_y = g_input_keyboard_menus.kb_ui_y;

}  // namespace larecomp::settings
