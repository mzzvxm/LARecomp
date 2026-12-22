#pragma once
// When the server browser asks again, and how long the master's list is reused (pure logic, no SDK).
//
// Every player with the browser open used to ask the master (an HTTP POST /servers) every 8 seconds, all in step, and a
// master that did not answer was asked again at the same pace. Now:
//   - the automatic refresh waits kAutoBaseMs plus a random 0..kJitterMs, so players do not arrive together;
//   - after a refresh that failed (the master did not answer, or no relay did) the wait doubles each time, up to kBackoffMaxMs;
//   - the master's list is reused for kMasterTtlMs by the automatic refreshes, so most of them only ask the relays;
//   - a refresh the player asks for ignores the wait, the backoff and the cached list.

#include <cstdint>
#include <map>
#include <string>

namespace larecomp::browser {

struct RefreshPolicy {
  static constexpr int64_t kAutoBaseMs = 20000;
  static constexpr int64_t kJitterMs = 5000;
  static constexpr int64_t kOfflineMs = 8000;  // while online is off: the setting is read again, no server is asked
  static constexpr int64_t kBackoffMaxMs = 120000;
  static constexpr int64_t kMasterTtlMs = 60000;

  // The outcome of a refresh that has just ended: false = the master (when one is set) or every relay did not answer.
  void Finished(bool ok) { failures_ = ok ? 0 : (failures_ < 16 ? failures_ + 1 : failures_); }
  int failures() const { return failures_; }

  // How long to wait after a refresh before the next automatic one. `random` is any 32-bit random number.
  int64_t AutoDelayMs(uint32_t random) const {
    int64_t base = kAutoBaseMs;
    for (int i = 0; i < failures_ && base < kBackoffMaxMs; ++i) base *= 2;
    if (base > kBackoffMaxMs) base = kBackoffMaxMs;
    return base + int64_t(random % uint32_t(kJitterMs + 1));
  }

 private:
  int failures_ = 0;
};

// The last good answer of the master per address, reused for kMasterTtlMs.
template <typename Answer>
class MasterCache {
 public:
  // The cached answer, or null when there is none, it is older than the limit, or `force` (a refresh the player asked for).
  const Answer* Find(const std::string& address, int64_t now_ms, bool force) const {
    if (force) return nullptr;
    auto it = entries_.find(address);
    if (it == entries_.end()) return nullptr;
    if (now_ms - it->second.at_ms >= RefreshPolicy::kMasterTtlMs) return nullptr;
    return &it->second.answer;
  }
  // Only an answer that was good is kept: a failure is never replayed.
  void Store(const std::string& address, const Answer& answer, int64_t now_ms) {
    entries_[address] = Entry{answer, now_ms};
  }

 private:
  struct Entry {
    Answer answer;
    int64_t at_ms = 0;
  };
  std::map<std::string, Entry> entries_;
};

}  // namespace larecomp::browser
