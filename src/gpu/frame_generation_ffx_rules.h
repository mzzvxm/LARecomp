#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

namespace mcla::gpu::ffx_fg {

template <class Header>
constexpr void LinkDescriptors(Header& create, Header& version, Header& backend, Header& override_id) {
  create.pNext = &version;
  version.pNext = &backend;
  backend.pNext = &override_id;
  override_id.pNext = nullptr;
}

struct PairTiming {
  int64_t real_due;
  bool count_generated;
};

constexpr PairTiming RealPresentTiming(bool has_generated, bool generated_presented,
                                      int64_t shown_at, int64_t delay, int64_t now,
                                      bool pace_from_attempts = false) {
  const bool count = has_generated && generated_presented;
  const bool paced = has_generated && (generated_presented || pace_from_attempts);
  return {paced && shown_at != 0 ? shown_at + delay : now, count};
}

// Windows historically paces from the attempted present, even on a failed call.
template <bool PaceFromAttempts, class PresentGenerated>
constexpr PairTiming PresentPair(bool has_generated, int64_t delay, int64_t now,
                                 PresentGenerated present_generated) {
  bool presented = false;
  const int64_t shown_at = has_generated ? present_generated(&presented) : 0;
  return RealPresentTiming(has_generated, presented, shown_at, delay, now, PaceFromAttempts);
}

// A frame's fence that the pacer had to wait less than this for was already signalled when it got
// there.
inline constexpr int64_t kFenceReadyUs = 1000;

// The part of the time between two guest hand-overs that the pacer paces from. The render thread's
// wait for a free slot is left out only when the pacer itself caused it: it found the frame's fence
// already signalled, so the GPU was ahead of it, and keeping the wait in would feed the pacer's own
// slowness back into its pace. When the pacer had to wait for the fence, the GPU is behind, the slot
// wait is part of what a frame takes, and leaving it out puts the two presents too close together.
// With both pictures copied early the pacer asks for a second back buffer before it looks at the
// fence, and that wait can already cover the GPU's frame: it counts with the fence's.
constexpr int64_t PacingGap(int64_t handed_apart_us, int64_t slot_wait_us, int64_t fence_wait_us,
                            int64_t second_image_wait_us = 0) {
  return fence_wait_us + second_image_wait_us < kFenceReadyUs ? handed_apart_us - slot_wait_us
                                                              : handed_apart_us;
}

// A second back buffer that does not come free costs its wait on every frame for as long as the
// pacer asks for two at once. After kMissedLimit pairs in a row without one it stops asking, for that
// swap chain: `chain` is any number that changes when the chain is made or resized.
class SecondImage {
 public:
  static constexpr uint32_t kMissedLimit = 5;

  bool Wanted(uint64_t chain) const { return chain != chain_ || missed_ < kMissedLimit; }

  // What a pair that asked for two got. True once, when this one reaches the limit.
  bool Note(uint64_t chain, bool missed) {
    if (chain != chain_) {
      chain_ = chain;
      missed_ = 0;
    }
    if (missed_ >= kMissedLimit) return false;  // a pair handed over before the limit was reached
    missed_ = missed ? missed_ + 1 : 0;
    return missed_ == kMissedLimit;
  }

 private:
  uint64_t chain_ = 0;
  uint32_t missed_ = 0;
};

enum class PacerWait { kAcquire, kFrameFence, kCopyFence, kDrainFence, kPause, kRetainedStop, kStop };

constexpr std::chrono::seconds WaitLimit(PacerWait kind) {
  switch (kind) {
    case PacerWait::kPause: return std::chrono::seconds(5);
    case PacerWait::kRetainedStop: return std::chrono::seconds(2);
    case PacerWait::kStop: return std::chrono::seconds(3);
    default: return std::chrono::seconds(1);  // the existing free-slot stall budget
  }
}

template <class Time>
constexpr bool WaitExpired(PacerWait kind, Time start, Time now) {
  return now - start >= WaitLimit(kind);
}

template <class Wait, class FallBack>
bool WaitOrFallBack(PacerWait kind, Wait wait, FallBack fall_back) {
  if (wait(WaitLimit(kind))) return true;
  fall_back();
  return false;
}

template <class Wait, class Timeout>
bool WaitForPacerPark(bool parked, bool hidden, bool timed_out, Wait wait, Timeout timeout) {
  // A late park still lets the operation finish, even after its wait expired.
  return parked || (!hidden && !timed_out && WaitOrFallBack(PacerWait::kPause, wait, timeout));
}

template <class Begin>
bool BeginParkedSwitch(bool parked, Begin begin) {
  if (!parked) return false;
  begin();
  return true;
}

inline bool MarkPacerTimeout(bool hidden, std::atomic<bool>& timed_out) {
  return !hidden && !timed_out.exchange(true);
}

// A timed-out stop is already in progress. Resume the switch once the old
// pacer has returned, without repeating the stop wait on every frame.
constexpr bool PacerStopPending(bool timed_out, bool stop_requested, bool running) {
  return timed_out && stop_requested && running;
}

struct PacerRecovery {
  bool Update(bool selected, bool hidden, bool active, bool timed_out) {
    window_pause = active && (hidden || window_pause);
    const bool new_timeout = timed_out && !seen_timeout;
    seen_timeout = timed_out;
    if (!selected) {
      timeouts = 0;
      retrying = false;
    } else if (new_timeout) {
      ++timeouts;
      retrying = true;
    }
    if (!selected || hidden || new_timeout) first = last = -1;
    return selected && new_timeout && Latched();
  }

  bool Latched() const { return timeouts >= 3; }
  bool CanGenerate(bool hidden, bool timed_out) const {
    return !hidden && !window_pause && !timed_out &&
           (!retrying || (!Latched() && first >= 0 && last - first >= 5'000'000));
  }

  void RealPresent(bool ok, int64_t now) {
    if (!retrying) return;
    if (!ok) {
      first = last = -1;
      return;
    }
    if (first < 0 || now - last >= 1'000'000) first = now;
    last = now;
  }

  bool window_pause = false;
  bool retrying = false;

 private:
  int64_t first = -1, last = -1;
  unsigned timeouts = 0;
  bool seen_timeout = false;
};

}  // namespace mcla::gpu::ffx_fg
