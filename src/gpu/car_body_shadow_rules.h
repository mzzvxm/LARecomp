#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>

namespace mcla::gpu::car_body_shadow {

#include "hlsl/car_body_shadow_limits.hlsli"

// Cover the 100 m view, with room for the box to reach the frame edge.
inline constexpr float kDistance = 115.0f;

using Vec3 = std::array<float, 3>;

struct Box {
  Vec3 center;
  std::array<Vec3, 3> axis;
  Vec3 half;
};

inline float Dot(const Vec3& a, const Vec3& b) {
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

struct DecalCoverage {
  uint32_t key;
  bool owned;
  bool submitted = false;
};

enum class DecalHandoff { kNoKey, kNoBody, kAmbiguous, kStock, kNotSubmitted, kApplied };

inline DecalHandoff Handoff(std::span<const DecalCoverage> coverage, uint32_t key, bool applied) {
  if (!key) return DecalHandoff::kNoKey;
  const auto first = std::lower_bound(coverage.begin(), coverage.end(), key,
      [](const DecalCoverage& body, uint32_t key) { return body.key < key; });
  if (first == coverage.end() || first->key != key) return DecalHandoff::kNoBody;
  if (first + 1 != coverage.end() && (first + 1)->key == key) return DecalHandoff::kAmbiguous;
  if (!first->owned) return DecalHandoff::kStock;
  return applied && first->submitted ? DecalHandoff::kApplied : DecalHandoff::kNotSubmitted;
}

}  // namespace mcla::gpu::car_body_shadow
