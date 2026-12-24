#pragma once
//
// The keyboard's answer to a game script that asks for a controller button. The pure part: which keys stand for which button, and what
// they are doing now. No game memory and no setting is touched here; the unit test is script_keys_test.cpp.
//
// Three of the game's scripts read the controller itself, not the game's action mappers: IS_BUTTON_DOWN (the car choice of a wager or
// pink slip hangout, the first car of a career) and IS_PAD_BUTTON_DOWN (the title screen). The keyboard's keys are only in the
// controller's record before the game is entered, so after that no key reached those scripts. hooks/script_input.cpp adds the keys to
// the answers of those two commands only: the record stays the controller's, so driving, the camera and the menus see nothing new.
//
// A key stands for a button when the button's prompt shows it: the same context and the same binding as prompt_glyphs.h. The d-pad has
// no prompt of its own: it is the menu's direction keys.

#include <array>
#include <cstdint>
#include <string_view>

#include "prompt_glyphs.h"

namespace larecomp::prompts {

// The bindings to look at for script button `button` (the bit of the controller's button mask), at most two: the first that has a key is
// the one the prompt shows. Both empty: no key stands for the button.
inline std::array<std::string_view, 2> ScriptButtonCvars(uint32_t button, Context ctx) {
  switch (button) {
    case 0: return KeyCvars(Slot::LT, ctx);
    case 1: return KeyCvars(Slot::RT, ctx);
    case 2: return KeyCvars(Slot::LB, ctx);
    case 3: return KeyCvars(Slot::RB, ctx);
    case 4: return KeyCvars(Slot::Y, ctx);
    case 5: return KeyCvars(Slot::B, ctx);
    case 6: return KeyCvars(Slot::A, ctx);
    case 7: return KeyCvars(Slot::X, ctx);
    case 8: return KeyCvars(Slot::Back, ctx);
    case 11: return KeyCvars(Slot::Start, ctx);
    case 12: return {"kb_ui_up", std::string_view()};
    case 13: return {"kb_ui_right", std::string_view()};
    case 14: return {"kb_ui_down", std::string_view()};
    case 15: return {"kb_ui_left", std::string_view()};
    default: return {};  // 9 and 10, the stick buttons
  }
}

struct ScriptKeys {
  bool down = false;     // a key of the button is held
  bool pressed = false;  // ... and one of them went down since the last input poll
};

// A key means what the prompt showed when it went down, for as long as it is held: a key that opens the pause menu is not that menu's
// accept a frame later, and a key that closes it is not the road's button afterwards. A key that went down on a pause page answers no
// script at all: the choice behind the page would be accepted by the menu's own Enter, and by the one that closes it, while it is held.
//
// `typing`: a text box or an overlay has the keyboard, and a script is told nothing. `keys_of(cvar)` = the key codes of a binding (empty
// for none), `down(code)` and `pressed(code)` = what that key is doing, `context_of(code)` = the screen's context when it went down,
// `paused(code)` = a pause page was up then.
template <class KeysOf, class Down, class Pressed, class ContextOf, class Paused>
ScriptKeys ReadScriptButton(uint32_t button, bool typing, KeysOf&& keys_of, Down&& down, Pressed&& pressed, ContextOf&& context_of,
                            Paused&& paused) {
  ScriptKeys out;
  if (typing) return out;
  for (Context ctx : {Context::Drive, Context::Menu}) {
    for (std::string_view cvar : ScriptButtonCvars(button, ctx)) {
      if (cvar.empty()) continue;
      const auto keys = keys_of(cvar);
      if (keys.empty()) continue;
      for (const auto key : keys) {
        // The map's prompts are the menu's keys.
        if (!down(key) || paused(key) || (context_of(key) == Context::Drive) != (ctx == Context::Drive)) continue;
        out.down = true;
        if (pressed(key)) out.pressed = true;
      }
      break;
    }
  }
  return out;
}

}  // namespace larecomp::prompts
