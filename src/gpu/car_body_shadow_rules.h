#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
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

struct Settings {
  bool player;
  bool other;
  bool skip;
  constexpr bool Active() const { return (player || other) && !skip; }
};

constexpr Settings SelectSettings(bool player, bool other, bool trace_available,
                                  bool skip_decal, bool use_game_decal) {
  if (skip_decal) return {false, false, true};
  if (!trace_available || use_game_decal) return {};
  return {player, other, false};
}

inline float Dot(const Vec3& a, const Vec3& b) {
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

// Host-only union of the submitted parts, before the view transform.
// A view-aligned box changes its centre and its size as the camera turns.
struct TraceBounds {
  Vec3 low{};
  Vec3 high{};
  bool valid = false;
  uint32_t owner = 0;

  template <typename Matrix>
  void Include(const Matrix& world, const float* lo, const float* hi) {
    for (int i = 0; i < 3; ++i) {
      double a = world[3][i], b = a;
      for (int j = 0; j < 3; ++j) {
        const double left = lo[j] * world[j][i], right = hi[j] * world[j][i];
        a += std::min(left, right);
        b += std::max(left, right);
      }
      low[i] = valid ? std::min(low[i], float(a)) : float(a);
      high[i] = valid ? std::max(high[i], float(b)) : float(b);
    }
    valid = true;
  }
};

inline constexpr size_t kNoTraceMatch = size_t(-1);
inline constexpr uint32_t kPlayerOwner = 1;  // other owners are guest pointers

// The player has a dedicated trace. For the others prefer the vehicle or
// ambient-car identity. Some draw lists lack an owner. Only accept those
// near the same body centre, never a different known vehicle.
inline size_t MatchTraceBounds(const Box& body, uint32_t owner, std::span<const TraceBounds> traces) {
  size_t best = kNoTraceMatch;
  float nearest = 0.45f * 0.45f;
  bool tied = false;
  for (size_t i = 0; i < traces.size(); ++i) {
    const auto& trace = traces[i];
    if (!trace.valid || (trace.owner && trace.owner != owner)) continue;
    if (!trace.owner && owner == kPlayerOwner) continue;
    Vec3 delta{}, span{};
    for (int axis = 0; axis < 3; ++axis) {
      delta[axis] = (trace.low[axis] + trace.high[axis]) * 0.5f - body.center[axis];
      span[axis] = trace.high[axis] - trace.low[axis];
    }
    // A wheel or a trim piece alone does not cover a car. Require at
    // least half the lower body's length and width in its own directions.
    const auto reach = [&](int side) {
      float length = 0;
      for (int j = 0; j < 3; ++j) length += span[j] * std::abs(body.axis[side][j]);
      return length;
    };
    if (!(reach(0) >= body.half[0] && reach(2) >= body.half[2] &&
          std::abs(Dot(delta, body.axis[1])) <= 2 * body.half[1])) continue;
    const float x = Dot(delta, body.axis[0]), z = Dot(delta, body.axis[2]);
    if (!(std::abs(x) < body.half[0] && std::abs(z) < body.half[2])) continue;
    const float distance = trace.owner ? -1.f : x * x + z * z;
    if (distance < nearest) {
      best = i;
      nearest = distance;
      tied = false;
    } else if (distance == nearest) {
      tied = true;
    }
  }
  return tied ? kNoTraceMatch : best;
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
