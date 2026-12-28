#pragma once
//
// What the car check says, to whom and when (car_guard.cpp). No game memory here, so the rules have a test of their
// own (car_guard_rules_test.cpp).
//

#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "protocol/chat_protocol.h"
#if __has_include("online_speak_live.h")
#include "online_speak_live.h"
#endif

namespace larecomp::car_guard {

// Automatic reports and votes both need a relay that requires version 3.
// Without version negotiation the game shares rooms with version 2.
inline bool RoomReportsEnabled() {
#if __has_include("online_speak_live.h")
  return online::VotesEnabled();
#else
  return false;
#endif
}

// Another player's name as it may go into a chat line and the log: a valid chat name as it is, anything else cut to its
// printable ASCII. Never longer than a chat name.
inline std::string CleanName(const std::string& name) {
  if (chat::ValidName(name)) return name;
  std::string s;
  for (char c : name)
    if (c >= 0x20 && c < 0x7F && s.size() < chat::kNameMax) s += c;
  return s;
}

// What a scrub changed, one line per kind of value ("rim size: 92 -> 28"). A kind is listed once, with the first
// value that was out of range.
//
// `lines` are the values nobody gets without editing a save: the players hear about them. `quiet` are the ones an
// honest player can carry (vinyl layers this game cannot draw, the worked-out mod value): the car is made safe and
// nobody hears of another player's. The owner is told of their own lost vinyl layers, in other words (VinylNotice).
struct Report {
  std::vector<std::string> lines, quiet;
  int count = 0;   // values changed, vinyl layers included
  int layers = 0;  // vinyl layers taken off

  void Add(const std::string& label, const std::string& from, const std::string& to) {
    ++count;
    const std::string head = label + ": ";
    for (const std::string& l : lines)
      if (l.compare(0, head.size(), head) == 0) return;
    lines.push_back(head + from + " -> " + to);
  }
  void AddQuiet(const std::string& line, int values) {
    count += values;
    quiet.push_back(line);
  }
  void AddVinyls(int removed) {
    layers += removed;
    AddQuiet("vinyls: " + std::to_string(removed) + " broken layer" + (removed == 1 ? "" : "s") + " removed", removed);
  }
  explicit operator bool() const { return count != 0; }
  // True when the owner of the car has something to be told, spoken values or lost layers.
  bool TellOwner() const { return Spoken() || layers != 0; }
  // True when there is something to tell a player.
  bool Spoken() const { return !lines.empty(); }
  // Everything, for the log.
  std::string Joined() const {
    std::string s;
    for (const std::vector<std::string>* list : {&lines, &quiet})
      for (const std::string& l : *list) s += (s.empty() ? "" : ", ") + l;
    return s;
  }
  // The spoken values, for one line of chat.
  std::string Short() const {
    constexpr size_t kMost = 2;
    std::string s;
    for (size_t i = 0; i < lines.size() && i < kMost; ++i) s += (i ? ", " : "") + lines[i];
    if (lines.size() > kMost) s += " and " + std::to_string(lines.size() - kMost) + " more";
    return s;
  }
};

// What the owner reads when layers came off their own car. Lines of at most 36 characters for a car name of up to 33,
// broken by the dialog's carriage return, and short enough for its smallest text buffer (127 bytes).
inline std::string VinylNotice(const std::string& car) {
  return "Some vinyl layers on your\r" + car + "\rcame from a mod that isn't\rinstalled. They were taken off.";
}

// The chat lines already given: one for a player's car in a whole room session.
class RoomLines {
 public:
  // True the first time this player's car comes up.
  bool Take(const std::string& player, const std::string& car, bool enabled = true) {
    if (!enabled) return false;
    if (said_.size() > 512) said_.clear();
    return said_.insert(player + '\n' + car).second;
  }
  // Told now and then whether a session is up. The flag drops for a moment between screens, so the list goes only
  // after it stayed down.
  bool Session(bool up, int64_t now_ms, uint32_t generation = 0) {
    const bool changed = generation != generation_;
    generation_ = generation;
    if (changed) said_.clear();
    if (up) {
      seen_ms_ = now_ms;
    } else if (now_ms - seen_ms_ > kGoneMs) {
      said_.clear();
    }
    return changed;
  }

 private:
  uint32_t generation_ = 0;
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

// A message box has to be answered, so it never opens while a clock runs, or in an online room.
constexpr bool OwnBoxMayOpen(const Moment& m) {
  if (m.in_room || m.box_up || m.racing || m.timed_event) return false;
  return m.garage || m.pause_menu || m.road;
}

}  // namespace larecomp::car_guard
