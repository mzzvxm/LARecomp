#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <string_view>

namespace mcla::gpu::env_hold {

// Ordered with the guest's draws and resolves through CompositeRecord.
inline constexpr uint32_t kDrawn = 0x7F000014u;
inline constexpr uint32_t kHeld = 0x7F000015u;
inline constexpr uint32_t kEnd = 0x7F000016u;
constexpr bool IsMarker(uint32_t marker) {
  return marker == kDrawn || marker == kHeld || marker == kEnd;
}

struct Eye {
  std::array<float, 3> position{};
  bool valid = false;
  uint64_t refresh = 0;
};

enum Reset : uint64_t { kEnvironment = 1, kCarReflection = 2, kSsr = 4 };

// A render packet can finish after the game thread has requested a newer scene.
class SceneRefresh {
 public:
  uint64_t Request() { return requested_.fetch_add(1, std::memory_order_acq_rel) + 1; }
  uint64_t Current() const { return requested_.load(std::memory_order_acquire); }
  bool Pending(uint64_t request) const {
    return (completed_.load(std::memory_order_acquire) >> kResetBits) < request &&
           abandoned_.load(std::memory_order_acquire) < request;
  }
  void Abandon(uint64_t request) {
    if (request == Current()) abandoned_.store(request, std::memory_order_release);
  }
  uint64_t Resets(uint64_t request) const {
    const uint64_t completed = completed_.load(std::memory_order_acquire);
    return (completed >> kResetBits) == request ? completed & ((1u << kResetBits) - 1) : 0;
  }
  template <class ResetHistories>
  void Complete(uint64_t request, ResetHistories reset_histories) {
    if (request != Current() || !Pending(request)) return;
    // Publish the masks with the resolved probe's epoch in one store.
    completed_.store((request << kResetBits) | kEnvironment | reset_histories(), std::memory_order_release);
  }

 private:
  static constexpr unsigned kResetBits = 3;
  std::atomic<uint64_t> requested_{0};
  std::atomic<uint64_t> completed_{0};
  std::atomic<uint64_t> abandoned_{0};
};
inline SceneRefresh g_scene_refresh;

// End carries the freshly rendered probe eye. Held carries the current view
// eye, which may have moved since the probe was rendered.
void SubmitMarker(uint32_t bucket, uint32_t renderer, const Eye& eye);

inline constexpr uint32_t kMapPage = 0x032E2u;
inline constexpr uint32_t kMipPage = 0x033E2u;
inline constexpr uint32_t kSpecPage = 0x032DEu;

// A ready bit applies only to the guest renderer that made these products.
// The consumer withdraws it on a missing/recreated product or at shutdown.
inline std::atomic<uint32_t> g_ready_renderer{0};
inline std::atomic<float> g_brightness{-1.0f};

// Legacy game stays at 1x. Auto now takes the same 2x choice on every GPU.
inline constexpr std::string_view kResolutionSetting = "mcla_gpu_env_resolution";
constexpr std::string_view Resolution(std::string_view value) {
  return value == "game" || value == "off" ? "off" : "on";
}

}  // namespace mcla::gpu::env_hold
