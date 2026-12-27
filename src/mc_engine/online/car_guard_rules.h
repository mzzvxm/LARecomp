#pragma once
//
// What the car check says, to whom and when (car_guard.cpp). No game memory here, so the rules have a test of their
// own (car_guard_rules_test.cpp).
//

#include <cstdint>
#include <set>
#include <string>

namespace larecomp::car_guard {

// The chat lines already given: one for a player's car in a whole room session.
class RoomLines {
 public:
  // True the first time this player's car comes up.
  bool Take(const std::string& player, const std::string& car) {
    if (said_.size() > 512) said_.clear();
    return said_.insert(player + '\n' + car).second;
  }
  // Told now and then whether a session is up. The flag drops for a moment between screens, so the list goes only
  // after it stayed down.
  void Session(bool up, int64_t now_ms) {
    if (up) {
      seen_ms_ = now_ms;
    } else if (now_ms - seen_ms_ > kGoneMs) {
      said_.clear();
    }
  }

 private:
  static constexpr int64_t kGoneMs = 10000;
  std::set<std::string> said_;
  int64_t seen_ms_ = 0;
};

// Where the player is, for the message box about their own car.
struct Moment {
  bool garage = false;       // the garage's menu or car view
  bool pause_menu = false;
  bool road = false;         // the game itself, no menu or loading screen
  bool box_up = false;       // another message box is open
  bool racing = false;       // a race is running, paused or not
  bool timed_event = false;  // Goal Attack or a tournament event
  bool in_room = false;      // an online session is up
};

// A message box has to be answered, so it never opens while a clock runs, and never over the road of an online room.
constexpr bool OwnBoxMayOpen(const Moment& m) {
  if (m.box_up || m.racing || m.timed_event) return false;
  if (m.garage || m.pause_menu) return true;
  return m.road && !m.in_room;
}

}  // namespace larecomp::car_guard
