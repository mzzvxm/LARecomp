#pragma once

#include <algorithm>
#include <array>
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

struct TraceBounds {
  Vec3 low;
  Vec3 high;
  bool valid;
};

inline constexpr size_t kNoTraceMatch = size_t(-1);

// The lower body is fitted to collision dimensions. Its square corners can
// project just past the rounded mesh as the camera turns (12 mm on the
// GT-R, 14 mm on a race opponent). Allow 2 cm only for matching. The cast
// keeps its original size and still requires one complete, unique trace.
inline size_t MatchTraceBounds(const TraceBounds& body, std::span<const TraceBounds> traces) {
  constexpr float kFitAllowance = 0.02f;
  if (!body.valid) return kNoTraceMatch;
  size_t match = kNoTraceMatch;
  for (size_t i = 0; i < traces.size(); ++i) {
    const auto& trace = traces[i];
    if (!trace.valid) continue;
    const bool contains = [&] {
      for (size_t axis = 0; axis < 3; ++axis) {
        if (!(trace.low[axis] - kFitAllowance <= body.low[axis] &&
              body.high[axis] <= trace.high[axis] + kFitAllowance)) return false;
      }
      return true;
    }();
    if (!contains) continue;
    if (match != kNoTraceMatch) return kNoTraceMatch;
    match = i;
  }
  return match;
}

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
