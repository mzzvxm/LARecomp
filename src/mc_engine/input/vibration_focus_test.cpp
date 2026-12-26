// Vibration across a switch out of the game and back (vibration_focus_core.h), with a fake pad that behaves as Windows and SDL do:
// a write made while the window is in the background is dropped, the pad is silent there and runs its last accepted level on
// return, and a write equal to the previous one never reaches the pad.

#include "vibration_focus_core.h"

#include <cstdio>

namespace {

int g_failed = 0;
void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++g_failed;
  }
}

struct FakePad {
  bool foreground = true;
  uint32_t sdl_last = 0;
  uint32_t held = 0;
  void Write(uint32_t level) {
    if (level == sdl_last) return;
    sdl_last = level;
    if (foreground) held = level;
  }
  uint32_t Motors() const { return foreground ? held : 0; }
};

struct Rig {
  larecomp::vibration::FocusGate gate;
  FakePad pad;
  int64_t now = 1000;
  bool enabled = true;
  void Ask(uint32_t level) { pad.Write(gate.GameAsks(0, level, enabled)); }
  void Run(int ms) {
    for (int t = 0; t < ms; t += 16) {
      gate.Tick(now += 16, enabled, [this](uint32_t, uint32_t level) { pad.Write(level); });
    }
  }
  // The window's event arrives after Windows has already moved the focus.
  void Focus(bool on) {
    pad.foreground = on;
    gate.SetFocus(on);
  }
};

constexpr uint32_t kRumble = 0x80004000u;
bool Silent(uint32_t level) { return level == 0; }

}  // namespace

int main() {
  {
    Rig r;
    r.Ask(kRumble);
    r.Run(100);
    r.Focus(false);
    r.Run(100);
    Check(Silent(r.pad.Motors()), "silent in the background");
    r.Ask(0);  // the game's stop, which the pad drops
    r.Run(100);
    r.Focus(true);
    r.Run(100);
    Check(Silent(r.pad.Motors()), "start, focus lost, stop, focus back: silent");
    Check(r.gate.Driven(0) == 0, "and the trigger rumble is told the motors are off");
  }
  {
    Rig r;
    r.Ask(kRumble);
    r.Focus(false);
    r.Run(100);
    r.Focus(true);
    r.Run(100);
    Check(r.pad.Motors() == kRumble, "a rumble the game never stopped comes back");
    Check(r.gate.Driven(0) == kRumble, "and is recorded as running");
  }
  {
    Rig r;
    r.Focus(false);
    r.Ask(kRumble);  // asked in the background: nothing may run there
    r.Run(100);
    Check(r.pad.sdl_last == 0, "nothing is written to run in the background");
    r.Focus(true);
    r.Run(100);
    Check(r.pad.Motors() == kRumble, "what was asked in the background runs on return");
  }
  {
    // The pad is not ready at the first write after the return: the later one reaches it.
    Rig r;
    r.Ask(kRumble);
    r.Focus(false);
    r.Ask(0);
    r.gate.SetFocus(true);
    r.Run(32);
    r.pad.foreground = true;
    r.Run(1200);
    Check(Silent(r.pad.Motors()), "a late pad is silenced by a resend");
  }
  {
    Rig r;
    r.Ask(kRumble);
    r.enabled = false;
    r.Run(32);
    Check(Silent(r.pad.Motors()), "turning vibration off stops a running motor");
    r.Focus(false);
    r.Focus(true);
    r.Run(1200);
    Check(Silent(r.pad.Motors()), "off stays off across a switch");
  }
  {
    Rig r;
    int writes = 0;
    r.gate.SetFocus(false);
    r.gate.SetFocus(true);
    r.gate.Tick(5000, true, [&](uint32_t, uint32_t) { ++writes; });
    Check(writes == 0, "a pad the game never asked about is left alone");
  }
  {
    Rig r;
    r.Ask(kRumble);
    r.gate.Stop([&](uint32_t, uint32_t level) { r.pad.Write(level); });
    Check(Silent(r.pad.Motors()), "closing while it rumbles: silent");
    r.Ask(kRumble);
    r.Run(100);
    r.Focus(false);
    r.Focus(true);
    r.Run(1200);
    Check(Silent(r.pad.Motors()), "nothing starts a motor again after the close");
    Check(r.gate.Driven(0) == 0, "and the triggers pass no motor level along");
  }
  {
    // The stop was dropped in the background, so SDL thinks the pad is silent: a plain stop would never reach it.
    Rig r;
    r.Ask(kRumble);
    r.Focus(false);
    r.Run(100);
    r.Ask(0);
    r.pad.foreground = true;
    r.gate.Stop([&](uint32_t, uint32_t level) { r.pad.Write(level); });
    Check(Silent(r.pad.Motors()), "closing after a dropped stop: silent");
  }
  {
    larecomp::vibration::FocusGate gate;
    int writes = 0;
    gate.Stop([&](uint32_t, uint32_t) { ++writes; });
    Check(writes == 0, "closing without a rumble writes nothing");
  }
  {
    // A loss and a gain so close that both events read "focused": the stop written in between was dropped.
    Rig r;
    r.gate.SetFocus(true);
    r.Run(1200);
    r.Ask(kRumble);
    r.pad.foreground = false;
    r.Ask(0);
    r.pad.foreground = true;
    r.gate.SetFocus(true);
    r.gate.SetFocus(true);
    r.Run(100);
    Check(Silent(r.pad.Motors()), "a quick loss and gain: silent");
  }
  {
    larecomp::vibration::FocusGate gate;
    larecomp::vibration::ReleaseAfterReturn release;
    Check(!release.Due(gate.Returns(), 0), "no release to repeat before a return");
    gate.SetFocus(false);
    Check(!release.Due(gate.Returns(), 10), "none while the window is away");
    gate.SetFocus(true);
    Check(release.Due(gate.Returns(), 1000), "the trigger release is repeated on return");
    Check(release.Due(gate.Returns(), 2000), "and for as long as the motors' rewrites");
    Check(!release.Due(gate.Returns(), 2001), "and then no more");
    gate.SetFocus(true);
    Check(release.Due(gate.Returns(), 3000), "every further return repeats it");
  }
  std::printf(g_failed ? "%d failed\n" : "passed\n", g_failed);
  return g_failed ? 1 : 0;
}
