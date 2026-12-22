#pragma once
// One outstanding read per table. The worker records when it finished, the game
// thread decides when the answer can be written. A pause between ticks is free.
#include <cstdint>

namespace tournament {

class ReplyGate {
 public:
  static constexpr int64_t kMaxAgeMs = 120000;
  enum class Verdict { kApply, kKeep, kDrop, kFail };

  // In sub_82740958 the two reads start in states 1 and 7 and wait in 2 and 8.
  // The count is part of the machine, the record and status pointers are fields.
  struct Machine {
    uint32_t owner = 0;
    uint32_t state = 0;
    uint32_t records = 0;
    uint32_t status = 0;
  };

  uint64_t Begin(Machine asker, int64_t now_ms) {
    asker_ = asker;
    born_ms_ = now_ms;
    active_ = true;
    ready_ = false;
    return ++seq_;
  }

  bool Finish(uint64_t seq, int64_t now_ms) {
    if (!active_ || seq != seq_ || ready_) return false;
    ready_ = true;
    finished_ms_ = now_ms;
    return true;
  }

  Verdict Tick(Machine live, int64_t now_ms) {
    if (!active_) return Verdict::kKeep;
    if (asker_.owner) {
      if (live.owner != asker_.owner) return Verdict::kKeep;
      // A fresh visit starts the read again even if the address is the same.
      if (live.state != asker_.state + 1 || live.records != asker_.records || live.status != asker_.status) {
        active_ = false;
        return Verdict::kDrop;
      }
    }
    const bool expired = (ready_ ? finished_ms_ : now_ms) - born_ms_ > kMaxAgeMs;
    if (!ready_ && !expired) return Verdict::kKeep;
    active_ = false;
    return expired ? Verdict::kFail : Verdict::kApply;
  }

 private:
  Machine asker_{};
  uint64_t seq_ = 0;
  int64_t born_ms_ = 0, finished_ms_ = 0;
  bool active_ = false, ready_ = false;
};

}  // namespace tournament
