#pragma once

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
                                      int64_t shown_at, int64_t delay, int64_t now) {
  const bool count = has_generated && generated_presented;
  return {count && shown_at != 0 ? shown_at + delay : now, count};
}

// Windows historically paces from the attempted present, even on a failed call.
template <bool CountAttempts, class PresentGenerated>
constexpr PairTiming PresentPair(bool has_generated, int64_t delay, int64_t now,
                                 PresentGenerated present_generated) {
  bool presented = false;
  const int64_t shown_at = has_generated ? present_generated(&presented) : 0;
  return RealPresentTiming(has_generated, CountAttempts || presented, shown_at, delay, now);
}

enum class PacerWait { kAcquire, kFrameFence, kCopyFence, kDrainFence, kPause, kStop };

constexpr std::chrono::seconds WaitLimit(PacerWait kind) {
  switch (kind) {
    case PacerWait::kPause: return std::chrono::seconds(5);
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

}  // namespace mcla::gpu::ffx_fg
