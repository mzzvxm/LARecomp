#pragma once
// The guest thread stamps each hand-over; the render thread reads by present
// number. A missing or overwritten stamp keeps the old samples-only rule.
// Current is thread-local and is valid on the render thread after BeginFrame.

#include <atomic>
#include <cstdint>

#include "pause_world_fx.h"
#include "scene_noise.h"

namespace mcla::gpu::view_context {

struct Context {
  bool session = false;
  gbuffer::MenuState menu = gbuffer::MenuState::kNone;
  bool garage = false;
  bool legacy = false;  // render-thread diagnostic, not part of the stamp
  float step = 0.0f;    // game seconds of the frame's update, before the time scale; 0: not known
};

// Samples are the guest's physical samples; the context only changes the view kind.
constexpr bool IsPause(uint32_t samples, Context context) {
  return samples == 4 && !(context.session && !context.legacy && context.menu == gbuffer::MenuState::kNone && !context.garage);
}
constexpr const char* MenuName(gbuffer::MenuState menu) {
  switch (menu) {
    case gbuffer::MenuState::kPause: return "pause";
    case gbuffer::MenuState::kPhoto: return "photo";
    case gbuffer::MenuState::kMap: return "map";
    default: return "none";
  }
}

struct Counts { uint64_t found = 0, missing = 0, online = 0, missing_after_online = 0; };
class Tracker {
 public:
  bool Observe(uint64_t frame, bool found, Context context) {
    if (frame == last_frame_) return false;  // another command list in this frame
    last_frame_ = frame;
    if (found) {
      ++counts_.found;
      if (context.session) { ++counts_.online; online_seen_ = true; }
    } else {
      ++counts_.missing;
      if (online_seen_) ++counts_.missing_after_online;
    }
    const bool pause = IsPause(4, context);
    const bool changed = !decision_seen_ || pause != pause_;
    pause_ = pause;
    decision_seen_ = true;
    return changed;
  }
  Counts Take() { Counts result = counts_; counts_ = {}; return result; }
 private:
  uint64_t last_frame_ = ~uint64_t(0);
  Counts counts_{};
  bool online_seen_ = false, decision_seen_ = false, pause_ = false;
};

inline constexpr uint64_t kRing = scene_noise::kRing;
class Stamps {
 public:
  Stamps() { for (auto& entry : entries_) entry.store(~uint64_t(0), std::memory_order_relaxed); }
  void Put(uint64_t frame, Context value) {
    if (frame >= (uint64_t(1) << 60) - 1) return;
    const uint64_t bits = uint64_t(value.session) | (uint64_t(value.menu) << 1) | (uint64_t(value.garage) << 3);
    steps_[frame % kRing].store(value.step, std::memory_order_relaxed);
    entries_[frame % kRing].store((frame << 4) | bits, std::memory_order_release);
  }
  Context Get(uint64_t frame, bool* found = nullptr) const {
    const uint64_t word = entries_[frame % kRing].load(std::memory_order_acquire);
    const bool valid = frame < (uint64_t(1) << 60) - 1 && (word >> 4) == frame;
    if (found) *found = valid;
    if (!valid) return {};
    return {bool(word & 1), static_cast<gbuffer::MenuState>((word >> 1) & 3), bool(word & 8), false,
            steps_[frame % kRing].load(std::memory_order_relaxed)};
  }
 private:
  std::atomic<uint64_t> entries_[kRing];
  std::atomic<float> steps_[kRing] = {};
};

inline Stamps& Frames() { static Stamps stamps; return stamps; }
inline thread_local Context current{};
inline thread_local bool stamped = false;
inline thread_local uint64_t current_frame = ~uint64_t(0);
inline thread_local bool current_legacy = false;
inline Context Current() { return current; }
inline bool HasStamp() { return stamped; }
inline bool UseStampedMenu() { return stamped && current.session && !current.legacy; }
inline void OnHandOver(Context context) {
  Frames().Put(scene_noise::Get().swaps.load(std::memory_order_relaxed), context);
}
inline void BeginFrame(bool legacy = false) {
  const uint64_t frame = scene_noise::Get().presents.load(std::memory_order_relaxed);
  if (frame != current_frame) { current_frame = frame; current_legacy = legacy; }
  current = Frames().Get(frame, &stamped);
  current.legacy = current_legacy;
}

}  // namespace mcla::gpu::view_context
