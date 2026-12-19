#pragma once

#include <atomic>
#include <cstdint>
#include <type_traits>

namespace mcla::gpu::traffic_shadow {

enum class Mode : uint8_t { kOff, kNear, kAll };

constexpr Mode CaptureMode(Mode requested, bool initializing) {
  return initializing ? Mode::kOff : requested;
}

struct Limits {
  float radius = 0.0f;
  uint32_t cars = 0;
  uint32_t cascades = 4;
};

// One selector decision, copied into the guest command stream as a unit.
struct FrameSelection {
  uint64_t frame = 0;
  Mode mode = Mode::kOff;
  Limits limits{};
  float cutoff = 0.0f;
};
static_assert(std::is_trivially_copyable_v<FrameSelection>);
inline constexpr uint32_t kInitialMarker = 0x7F00001Au;

using FrameBoundary = FrameSelection (*)(bool initializing);
inline std::atomic<FrameBoundary> guest_boundary{nullptr};

inline FrameSelection CaptureNextFrame(bool initializing = false) {
  const auto callback = guest_boundary.load(std::memory_order_acquire);
  return callback ? callback(initializing) : FrameSelection{};
}

// The snapshot is taken at the guest swap, before the present is enqueued.
template <typename Present>
inline void PresentNextFrame(Present&& present) {
  present(CaptureNextFrame());
}

}  // namespace mcla::gpu::traffic_shadow
