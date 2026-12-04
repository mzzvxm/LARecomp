#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>

namespace mcla::gpu::rt_as {

inline constexpr uint32_t kQueriesPerBatch = 16;
inline constexpr uint32_t kCopiesPerFrame = 8;
inline constexpr uint64_t kCompactionHeadroom = 16ull << 20;
inline constexpr uint64_t kASAlignment = 256;
inline constexpr uint64_t kAllocationAlignment = 64ull << 10;

inline constexpr uint64_t CompactBytes(uint64_t original, uint64_t reported) {
  if (reported == 0 || reported > std::numeric_limits<uint64_t>::max() - (kASAlignment - 1)) return 0;
  const uint64_t rounded = (reported + kASAlignment - 1) & ~(kASAlignment - 1);
  return rounded < original ? rounded : 0;
}

// Charge at least a D3D12 buffer placement per candidate, including small BLASes.
inline constexpr uint64_t ReservationBytes(uint64_t original) {
  if (original == 0 || original > kCompactionHeadroom) return 0;
  return (original + kAllocationAlignment - 1) & ~(kAllocationAlignment - 1);
}

inline constexpr bool CanReserve(uint64_t held, uint64_t original) {
  const uint64_t charge = ReservationBytes(original);
  return charge != 0 && held <= kCompactionHeadroom && charge <= kCompactionHeadroom - held;
}

struct CompactionMemory {
  uint64_t reserved = 0;  // charged until the original allocation can be released
  uint64_t extra = 0;     // live compact destinations and retired originals

  void BeginCopy(uint64_t charge, uint64_t compact) {
    reserved += charge;
    extra += compact;
  }
  void Publish(uint64_t original, uint64_t compact) {
    extra += original - compact;
  }
  void CancelCopy(uint64_t charge, uint64_t compact) {
    reserved -= charge;
    extra -= compact;
  }
  void RetireOriginal(uint64_t charge, uint64_t original) {
    reserved -= charge;
    extra -= original;
  }
};

inline constexpr bool MatchesGeneration(uint64_t expected, uint64_t actual) {
  return expected != 0 && expected == actual;
}

enum class CopyResult { kWait, kDrop, kRetry, kPublish };

inline constexpr CopyResult FinishCopy(bool settled, bool completed, bool same_generation, bool enabled) {
  if (!settled) return CopyResult::kWait;
  if (!same_generation) return CopyResult::kDrop;
  return completed && enabled ? CopyResult::kPublish : CopyResult::kRetry;
}

// Store the descriptor fields explicitly. The generation identifies the BLAS even
// when an allocator reuses both the native address and the handle.
struct InstanceKey {
  uint64_t generation = 0;
  uint32_t id = 0;
  uint32_t mask = 0;
  uint32_t hit_group = 0;
  bool cull_disabled = false;
  std::array<uint32_t, 12> transform{};
  float world_translation_magnitude = 0.0f;
  bool SameDescriptor(const InstanceKey& other) const {
    return generation == other.generation && id == other.id && mask == other.mask &&
           hit_group == other.hit_group && cull_disabled == other.cull_disabled;
  }
  bool operator==(const InstanceKey& other) const {
    return SameDescriptor(other) && transform == other.transform;
  }
};

template <typename Instance>
InstanceKey KeyOf(const Instance& instance, uint64_t generation, float world_translation_magnitude = 0.0f) {
  InstanceKey key{generation, instance.instanceID, instance.instanceMask, instance.instanceContributionToHitGroupIndex, instance.cullDisable};
  key.world_translation_magnitude = world_translation_magnitude;
  static_assert(sizeof(key.transform) == sizeof(instance.transform.m));
  std::memcpy(key.transform.data(), instance.transform.m, sizeof(key.transform));
  return key;
}

inline bool CanReuse(bool enabled, bool completed, bool fast_build, bool previous_fast_build,
                     std::span<const InstanceKey> previous, std::span<const InstanceKey> current, std::size_t camera_cars = 0) {
  if (!enabled || !completed || fast_build != previous_fast_build || current.empty() || previous.size() != current.size()) return false;
  for (std::size_t i = 0; i < current.size(); ++i) {
    const InstanceKey& old = previous[i];
    const InstanceKey& now = current[i];
    if (now.generation == 0) return false;
    if (now == old) continue;
    if (i >= camera_cars || !now.SameDescriptor(old)) return false;
    // The guest's translation is float32 in world space. Allow two float
    // steps at its largest coordinate (or at 1 m near the origin), capped at
    // 1 mm per view-space component against the last actual build.
    const float magnitude = std::max({1.0f, old.world_translation_magnitude, now.world_translation_magnitude});
    const float step = std::nextafter(magnitude, std::numeric_limits<float>::infinity()) - magnitude;
    const float translation_tolerance = std::min(2.0f * step, 0.001f);
    for (std::size_t j = 0; j < now.transform.size(); ++j) {
      const float delta = std::bit_cast<float>(now.transform[j]) - std::bit_cast<float>(old.transform[j]);
      const float tolerance = j % 4 == 3 ? translation_tolerance : 0.00001f;
      if (!(std::fabs(delta) <= tolerance)) return false;
    }
  }
  return true;
}

}  // namespace mcla::gpu::rt_as
