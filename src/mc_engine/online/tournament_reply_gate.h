#pragma once
// Which tournament replies may still be written into the game.
//
// A reply is queued by a worker thread and applied on the game thread at a later tick of the state machine that asked
// (tournament.cpp). The request holds guest pointers (record array, count, status) that belong to that machine. When the
// player leaves the tournament menu while the server is slow, the machine is freed; a reply applied afterwards writes into
// memory that is free or used by something else. A reply is applied only when
//   - no newer request of the same kind was made (the newer one owns the pointers now),
//   - it is not older than kMaxAgeMs,
//   - the machine that asked has not been away: a machine that does not tick for kAwayMs has been left and its pointers are
//     dead, even when a new machine is allocated at the same address (its epoch changed),
//   - the tick that applies it is the asker's own tick (owner 0 = the asker is not known: the other rules only).
// Pure logic, no SDK.

#include <cstdint>

namespace tournament {

class ReplyGate {
 public:
  static constexpr int kKinds = 2;
  static constexpr int kOwners = 4;
  static constexpr int64_t kAwayMs = 3000;
  static constexpr int64_t kMaxAgeMs = 120000;

  struct Stamp {
    uint32_t seq = 0;
    uint32_t epoch = 0;
    uint32_t owner = 0;  // the machine whose tick made the request, 0 = not known
    int64_t born_ms = 0;
  };
  enum class Verdict { kApply, kKeep, kDrop };

  // A tick of the machine `owner` (its address): one that comes long after the last one means it was left in between.
  void Tick(uint32_t owner, int64_t now_ms) {
    if (!owner) return;
    Slot& s = SlotFor(owner);
    if (s.last_ms != 0 && now_ms - s.last_ms > kAwayMs) s.epoch = ++epoch_clock_;
    s.last_ms = now_ms;
  }

  // A request of `kind` made during a tick of `owner` (0 outside of one).
  Stamp Begin(int kind, uint32_t owner, int64_t now_ms) {
    Stamp st;
    st.seq = ++latest_[Clamp(kind)];
    st.owner = owner;
    st.epoch = owner ? SlotFor(owner).epoch : 0;
    st.born_ms = now_ms;
    return st;
  }

  // What to do with the reply to `st` during a tick of `tick_owner`.
  Verdict Judge(int kind, const Stamp& st, uint32_t tick_owner, int64_t now_ms) {
    if (st.seq != latest_[Clamp(kind)]) return Verdict::kDrop;
    if (now_ms - st.born_ms > kMaxAgeMs) return Verdict::kDrop;
    if (st.owner) {
      if (SlotFor(st.owner).epoch != st.epoch) return Verdict::kDrop;
      if (st.owner != tick_owner) return Verdict::kKeep;
    }
    return Verdict::kApply;
  }

 private:
  struct Slot {
    uint32_t owner = 0;
    int64_t last_ms = 0;
    uint32_t epoch = 0;
  };
  static int Clamp(int kind) { return kind < 0 ? 0 : (kind >= kKinds ? kKinds - 1 : kind); }
  // The slot of `owner`; a machine never seen takes a free one, or the one idle longest. Every epoch comes from one counter,
  // so a stamp made for an evicted or left machine never matches a later one.
  Slot& SlotFor(uint32_t owner) {
    Slot* oldest = &slots_[0];
    for (Slot& s : slots_) {
      if (s.owner == owner) return s;
      if (s.last_ms < oldest->last_ms) oldest = &s;
    }
    Slot& s = *oldest;
    s = Slot{};
    s.owner = owner;
    s.epoch = ++epoch_clock_;
    return s;
  }

  uint32_t latest_[kKinds] = {};
  uint32_t epoch_clock_ = 0;
  Slot slots_[kOwners] = {};
};

}  // namespace tournament
