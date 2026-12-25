#pragma once
//
// Whether the RESOLUTION row can be used in a window under gamescope (the Steam Deck's Game Mode, or
// gamescope run by hand). A game that Steam started keeps the window size it asks for, and gamescope
// scales it to the screen. A window gamescope knows no Steam game for is put back to the screen's size
// some frames later. Which of the two this is shows only by asking, so the row starts usable and goes
// grey once a size has been refused. No SDL and no SDK here, so that display_sizes_test.cpp checks it.

#include <atomic>

namespace mcla::display {

class SizeRefusal {
 public:
  void SetGamescope(bool gamescope) { gamescope_.store(gamescope); }
  bool Gamescope() const { return gamescope_.load(); }

  // Any thread: the row is grey and shows the window's own size.
  bool Fixed() const { return fixed_.load(); }

  // Whether the window is looked at again. Under gamescope a size it has now can still be taken back.
  bool LookAgain(bool has_the_size, bool last_look) const {
    return !last_look && (!has_the_size || Gamescope());
  }

  // The last look found another size than the one asked.
  void Refused() { fixed_.store(Gamescope()); }
  // DISPLAY MODE changed: the next size is asked afresh.
  void ModeChanged() { fixed_.store(false); }

 private:
  std::atomic<bool> gamescope_{false};
  std::atomic<bool> fixed_{false};
};

}  // namespace mcla::display
