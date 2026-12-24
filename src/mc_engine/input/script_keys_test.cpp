// The keys that answer a script's controller question (script_keys.h):
//   cmake --build <build dir> --target larecomp_script_keys_test, then run <build dir>/larecomp_script_keys_test (exit 0 = passed).

#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "script_keys.h"

using namespace larecomp::prompts;

namespace {

int g_failures = 0;
#define CHECK(x) \
  do { \
    if (!(x)) { \
      std::printf("FAIL line %d: %s\n", __LINE__, #x); \
      ++g_failures; \
    } \
  } while (0)

struct Keyboard {
  // The default bindings, one number a key.
  enum Key { Return = 1, Space, Escape, Backspace, Control, Left, Right, A, D, H, Q, E, C, Shift };
  std::map<std::string, std::vector<int>, std::less<>> bindings = {
      {"kb_ui_accept", {Return, Space}},  {"kb_ui_back", {Escape, Backspace}}, {"kb_ui_left", {Left, A}},
      {"kb_ui_right", {Right, D}},        {"kb_ui_start", {Escape}},           {"kb_ui_lb", {Q}},
      {"kb_ui_rb", {E}},                  {"kb_drive_handbrake", {Space}},     {"kb_drive_weight", {Control}},
      {"kb_drive_special", {Shift}},      {"kb_drive_camera", {C}},
  };
  std::set<int> held, fresh;
  bool typing = false;
  bool paused = false;               // a pause page was up when the held keys went down
  Context context = Context::Drive;  // of the screen when the held keys went down

  void Press(int key) { held = {key}, fresh = {key}; }
  ScriptKeys Read(uint32_t button) const {
    return ReadScriptButton(
        button, typing,
        [&](std::string_view cvar) {
          const auto it = bindings.find(cvar);
          return it == bindings.end() ? std::vector<int>() : it->second;
        },
        [&](int k) { return held.count(k) != 0; }, [&](int k) { return fresh.count(k) != 0; }, [&](int) { return context; },
        [&](int) { return paused; });
  }
  // The buttons a script would be told are pressed, as a bit mask.
  uint32_t Pressed(Context ctx) {
    context = ctx;
    uint32_t mask = 0;
    for (uint32_t b = 0; b < 16; ++b)
      if (Read(b).pressed) mask |= 1u << b;
    return mask;
  }
};

constexpr uint32_t Bit(uint32_t b) { return 1u << b; }

}  // namespace

int main() {
  Keyboard kb;
  // The hangout's car choice: the prompt shows SPACE to accept and CTRL to go back (the driving keys).
  kb.Press(Keyboard::Space);
  CHECK(kb.Pressed(Context::Drive) == Bit(6));
  kb.Press(Keyboard::Control);
  CHECK(kb.Pressed(Context::Drive) == Bit(5));
  // The next and previous car: the d-pad, with the menu's direction keys.
  kb.Press(Keyboard::Left);
  CHECK(kb.Pressed(Context::Drive) == Bit(15));
  kb.Press(Keyboard::D);
  CHECK(kb.Pressed(Context::Drive) == Bit(13));
  // On the road a key that the prompt does not show is not the button.
  kb.Press(Keyboard::Return);
  CHECK(kb.Pressed(Context::Drive) == 0);
  CHECK(kb.Pressed(Context::Menu) == Bit(6));
  kb.Press(Keyboard::Backspace);
  CHECK(kb.Pressed(Context::Drive) == 0);
  CHECK(kb.Pressed(Context::Menu) == Bit(5));
  // Escape is Start on the road and nothing else.
  kb.Press(Keyboard::Escape);
  CHECK(kb.Pressed(Context::Drive) == Bit(11));

  // A remapped key acts as the cap that is shown, and the old key does not.
  kb.bindings["kb_drive_handbrake"] = {Keyboard::H};
  kb.Press(Keyboard::H);
  CHECK(kb.Pressed(Context::Drive) == Bit(6));
  kb.Press(Keyboard::Space);
  CHECK(kb.Pressed(Context::Drive) == 0);
  // With no driving key the prompt shows the menu's, and so it is the menu's that acts.
  kb.bindings["kb_drive_handbrake"] = {};
  kb.Press(Keyboard::Return);
  CHECK(kb.Pressed(Context::Drive) == Bit(6));

  // Held is not pressed: a key that was already down answers no press.
  kb.context = Context::Drive;
  kb.held = {Keyboard::Control};
  kb.fresh.clear();
  CHECK(kb.Read(5).down);
  CHECK(!kb.Read(5).pressed);

  // A key keeps the meaning it went down with. Return on the road opens the pause menu (it is Start there); held into that menu it
  // is still not the menu's accept, and a key that went down in the menu is not the road's button after it closes.
  kb.held = {Keyboard::Return};
  kb.bindings["kb_drive_handbrake"] = {Keyboard::Space};
  kb.context = Context::Drive;
  CHECK(!kb.Read(6).down);
  kb.held = {Keyboard::Backspace};
  kb.context = Context::Menu;
  CHECK(kb.Read(5).down);
  kb.context = Context::Map;  // the full map's keys are the map's alone
  CHECK(!kb.Read(5).down);
  kb.context = Context::Drive;
  CHECK(!kb.Read(5).down);

  // On a pause page over the car choice the menu's keys are the menu's alone, Continue's Enter included while it is still held after the
  // page has closed. The next press counts again.
  kb.paused = true;
  for (int key : {Keyboard::Return, Keyboard::Space, Keyboard::Backspace, Keyboard::Left, Keyboard::D}) {
    kb.Press(key);
    CHECK(kb.Pressed(Context::Menu) == 0);
  }
  kb.held = {Keyboard::Return};
  kb.fresh.clear();
  kb.context = Context::Menu;
  CHECK(!kb.Read(6).down);
  kb.paused = false;
  kb.Press(Keyboard::Space);
  CHECK(kb.Pressed(Context::Drive) == Bit(6));

  // Typing in a text box: nothing, whatever is down.
  kb.Press(Keyboard::Control);
  kb.typing = true;
  CHECK(kb.Pressed(Context::Drive) == 0);
  CHECK(!kb.Read(5).down);
  kb.typing = false;

  // Numbers with no key: the stick buttons, and anything past the mask.
  CHECK(!kb.Read(9).down);
  CHECK(!kb.Read(10).down);
  CHECK(!kb.Read(31).down);

  if (g_failures) {
    std::printf("%d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("script_keys: all passed\n");
  return 0;
}
