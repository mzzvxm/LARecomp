#pragma once
// What the pads' drivers are told about vibration when the window loses and regains the focus.
//
// Windows mutes a pad while the game's window is in the background and drops what is written to it then; on return the pad runs
// the last level it accepted. So a stop the game asked for in the background was lost, and the motors ran until the game's next
// change. The drivers get silence while the window is in the background and, on return, the level the game last asked for, stops
// included. SDL skips a write equal to its last one, so that rewrite goes after a write that differs by one step of 65535.
//
// A level is both motor speeds in one word, the left one in the high half. Standard library only (vibration_focus_test.cpp).
// SetFocus and Stop may come from any thread; GameAsks and Tick are the game's thread, Driven() is read by any.

#include <atomic>
#include <cstdint>
#include <mutex>

namespace larecomp::vibration {

inline constexpr uint32_t kUsers = 4;
// Written again this long after the return as well: the pad may not take the first one yet.
inline constexpr int64_t kResendAfterMs[] = {0, 250, 1000};

class FocusGate {
 public:
  // Every "focused" counts as a return, also one after another "focused": the window's events carry no direction, so a quick
  // loss and gain is read as two of those, and what was written in between was dropped all the same.
  void SetFocus(bool focused) {
    focused_.store(focused);
    if (focused) returns_.fetch_add(1);
  }

  uint32_t Returns() const { return returns_.load(); }

  // The game asks for `level`: returns what to write now.
  uint32_t GameAsks(uint32_t user, uint32_t level, bool enabled) {
    if (user >= kUsers) return level;
    asked_[user] = level;
    used_[user] = true;
    const uint32_t write = enabled && focused_.load() && !stopped_.load() ? level : 0;
    driven_[user].store(write, std::memory_order_relaxed);
    return write;
  }

  // Once a frame. `write(user, level)` sends to the drivers.
  template <typename Write>
  void Tick(int64_t now_ms, bool enabled, Write&& write) {
    const std::lock_guard<std::mutex> lock(write_mutex_);
    if (stopped_.load()) return;
    if (const uint32_t returns = returns_.load(); returns != seen_returns_) {
      seen_returns_ = returns;
      returned_ms_ = now_ms;
      resends_ = 0;
    }
    const bool focused = focused_.load();
    bool resend = false;
    while (focused && resends_ < kResends && now_ms - returned_ms_ >= kResendAfterMs[resends_]) {
      ++resends_;
      resend = true;
    }
    for (uint32_t user = 0; user < kUsers; ++user) {
      if (!used_[user]) continue;
      const uint32_t wanted = enabled && focused ? asked_[user] : 0;
      if (resend) {
        write(user, wanted ^ 0x00010000u);
      } else if (wanted == driven_[user].load(std::memory_order_relaxed)) {
        continue;
      }
      write(user, wanted);
      driven_[user].store(wanted, std::memory_order_relaxed);
    }
  }

  // The game is closing: silence, for good. The step before the stop is for a stop the pad dropped in the background.
  template <typename Write>
  void Stop(Write&& write) {
    const std::lock_guard<std::mutex> lock(write_mutex_);
    stopped_.store(true);
    for (uint32_t user = 0; user < kUsers; ++user) {
      if (!used_[user]) continue;
      write(user, 0x00010000u);
      write(user, 0);
      driven_[user].store(0, std::memory_order_relaxed);
    }
  }

  uint32_t Driven(uint32_t user) const { return user < kUsers ? driven_[user].load(std::memory_order_relaxed) : 0; }

 private:
  static constexpr uint32_t kResends = sizeof(kResendAfterMs) / sizeof(kResendAfterMs[0]);
  std::mutex write_mutex_;  // Tick against Stop
  std::atomic<bool> focused_{true};
  std::atomic<bool> stopped_{false};
  std::atomic<uint32_t> returns_{0};
  std::atomic<uint32_t> driven_[kUsers]{};
  uint32_t asked_[kUsers]{};
  std::atomic<bool> used_[kUsers]{};
  uint32_t seen_returns_ = 0;
  int64_t returned_ms_ = 0;
  uint32_t resends_ = kResends;  // nothing to resend before the first return
};

// The trigger motors have their own writer (impulse_triggers.cpp), whose release in the background is dropped the same way. Due()
// says to write the release again, pad shaking or not: for a while after each return, as long as the motors' own rewrites go on.
class ReleaseAfterReturn {
 public:
  bool Due(uint32_t returns, int64_t now_ms) {
    if (returns != seen_) {
      seen_ = returns;
      until_ms_ = now_ms + kResendAfterMs[2];
      return true;
    }
    return now_ms <= until_ms_;
  }

 private:
  uint32_t seen_ = 0;
  int64_t until_ms_ = -1;
};

}  // namespace larecomp::vibration
