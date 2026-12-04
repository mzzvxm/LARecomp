#pragma once

#include <algorithm>
#include <cmath>

namespace mcla::gpu::car_lamp_body {

// The car's render origin and rear axis, or the centre and half length of its
// bounds projected onto that axis. A zero half length means only the pose is known.
struct Body {
  float centre[3] = {};
  float back[3] = {};
  float half_length = 0.0f;

  bool HasPose() const { return back[0] != 0.0f || back[1] != 0.0f || back[2] != 0.0f; }
};

inline Body FromPose(const double rows[4][3]) {
  const double back_length = std::hypot(rows[2][0], rows[2][1], rows[2][2]);
  if (!(back_length > 0.5 && back_length < 2.0)) return {};
  Body out;
  for (int c = 0; c < 3; ++c) {
    if (!std::isfinite(rows[3][c]) || std::abs(rows[3][c]) > 1.0e6) return {};
    out.centre[c] = float(rows[3][c]);
    out.back[c] = float(rows[2][c] / back_length);
  }
  return out;
}

inline Body FromBox(const double rows[4][3], const float low[3], const float high[3]) {
  Body out = FromPose(rows);
  if (!out.HasPose()) return out;
  double centre[3] = {rows[3][0], rows[3][1], rows[3][2]};
  double half_length = 0.0;
  for (int i = 0; i < 3; ++i) {
    if (!std::isfinite(low[i]) || !std::isfinite(high[i]) || high[i] < low[i]) return out;
    double projection = 0.0;
    for (int c = 0; c < 3; ++c) {
      centre[c] += rows[i][c] * (double(low[i]) + double(high[i])) * 0.5;
      projection += rows[i][c] * out.back[c];
    }
    half_length += std::abs(projection) * (double(high[i]) - double(low[i])) * 0.5;
  }
  if (!(half_length >= 0.4 && half_length <= 12.0)) return out;
  for (double value : centre)
    if (!std::isfinite(value) || std::abs(value) > 1.0e6) return out;
  for (int c = 0; c < 3; ++c) {
    out.centre[c] = float(centre[c]);
  }
  out.half_length = float(half_length);
  return out;
}

inline float AlongBody(const Body& body, const float point[3]) {
  float depth = 0.0f;
  for (int c = 0; c < 3; ++c) depth += (point[c] - body.centre[c]) * body.back[c];
  return depth;
}

// Move an emitter only along its beam axis and only far enough for the cone
// to start outside the box. Leave already exterior lenses at their positions.
inline void PlaceOutside(const Body& body, bool front, float position[3], float direction[3]) {
  const float sign = front ? -1.0f : 1.0f;
  const float move = body.half_length > 0.0f ? std::max(0.0f, body.half_length + 0.01f - sign * AlongBody(body, position)) : 0.0f;
  for (int c = 0; c < 3; ++c) {
    direction[c] = sign * body.back[c];
    position[c] += move * direction[c];
  }
}

// A car-space box in world coordinates, in four float4 rows for the light pass.
struct NeonBody {
  float centre[4] = {};
  float axis_half[3][4] = {};

  bool Valid() const { return axis_half[0][3] > 0.0f; }
};
static_assert(sizeof(NeonBody) == 64);

inline NeonBody NeonBodyFromBox(const double rows[4][3], const float low[3], const float high[3]) {
  NeonBody out;
  double centre[3] = {rows[3][0], rows[3][1], rows[3][2]};
  for (int axis = 0; axis < 3; ++axis) {
    const double length = std::hypot(rows[axis][0], rows[axis][1], rows[axis][2]);
    const double extent = double(high[axis]) - low[axis];
    if (!(length > 0.5 && length < 2.0 && extent > 0.0 && extent < 24.0)) return {};
    for (int c = 0; c < 3; ++c) {
      out.axis_half[axis][c] = float(rows[axis][c] / length);
      centre[c] += rows[axis][c] * (double(high[axis]) + low[axis]) * 0.5;
    }
    out.axis_half[axis][3] = float(length * extent * 0.5);
  }
  for (int c = 0; c < 3; ++c) {
    if (!std::isfinite(centre[c]) || std::abs(centre[c]) > 1.0e6) return {};
    out.centre[c] = float(centre[c]);
  }
  return out;
}

inline NeonBody NeonBodyFromCollisionBox(const double rows[4][3], const float low[3], const float high[3]) {
  const auto body = NeonBodyFromBox(rows, low, high);
  const float width = high[0] - low[0];
  const float length = high[2] - low[2];
  // Motorcycle collision bodies are under one metre wide and under three metres long.
  if (!body.Valid() || width >= 1.0f || length >= 3.0f) return body;

  // Use the upper part of the bike around its fairing and the rider's head.
  // The legs are exposed to the tube at the sides below this region.
  const float rider_low[] = {low[0], std::max(low[1], high[1] - 0.15f), low[2]};
  const float rider_high[] = {high[0], high[1] + 0.60f, high[2]};
  return NeonBodyFromBox(rows, rider_low, rider_high);
}

}  // namespace mcla::gpu::car_lamp_body
