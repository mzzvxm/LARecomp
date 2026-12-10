#pragma once

#include <atomic>
#include <cstdint>

#include "pause_world_fx.h"
#include "scene_noise.h"

namespace mcla::gpu::view_context {

struct Context {
  bool session = false;
  gbuffer::MenuState menu = gbuffer::MenuState::kNone;
  bool garage = false;
};

// Samples are the guest's physical samples; the context only changes the view kind.
constexpr bool IsPause(uint32_t samples, Context context) {
  return samples == 4 && !(context.session && context.menu == gbuffer::MenuState::kNone && !context.garage);
}

inline constexpr uint64_t kRing = scene_noise::kRing;
class Stamps {
 public:
  Stamps() { for (auto& entry : entries_) entry.store(~uint64_t(0), std::memory_order_relaxed); }
  void Put(uint64_t frame, Context value) {
    if (frame >= (uint64_t(1) << 60) - 1) return;
    const uint64_t bits = uint64_t(value.session) | (uint64_t(value.menu) << 1) | (uint64_t(value.garage) << 3);
    entries_[frame % kRing].store((frame << 4) | bits, std::memory_order_release);
  }
  Context Get(uint64_t frame, bool* found = nullptr) const {
    const uint64_t word = entries_[frame % kRing].load(std::memory_order_acquire);
    const bool valid = frame < (uint64_t(1) << 60) - 1 && (word >> 4) == frame;
    if (found) *found = valid;
    if (!valid) return {};
    return {bool(word & 1), static_cast<gbuffer::MenuState>((word >> 1) & 3), bool(word & 8)};
  }
 private:
  std::atomic<uint64_t> entries_[kRing];
};

inline Stamps& Frames() { static Stamps stamps; return stamps; }
inline thread_local Context current{};
inline thread_local bool stamped = false;
inline Context Current() { return current; }
inline bool HasStamp() { return stamped; }
inline bool UseStampedMenu() { return stamped && current.session; }
inline void OnHandOver(Context context) {
  Frames().Put(scene_noise::Get().swaps.load(std::memory_order_relaxed), context);
}
inline void BeginFrame() {
  current = Frames().Get(scene_noise::Get().presents.load(std::memory_order_relaxed), &stamped);
}

}  // namespace mcla::gpu::view_context
