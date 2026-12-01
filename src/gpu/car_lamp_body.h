#pragma once

#include <algorithm>
#include <cmath>

namespace mcla::gpu::car_lamp_body {

// The car's bounds projected onto the back row of its render transform.
// A light at either support plane faces no point in the box.
struct Body {
  float centre[3] = {};
  float back[3] = {};
  float half_length = 0.0f;
};

inline Body FromBox(const double rows[4][3], const float low[3], const float high[3]) {
  const double back_length = std::hypot(rows[2][0], rows[2][1], rows[2][2]);
  if (!(back_length > 0.5 && back_length < 2.0)) return {};
  Body out;
  double centre[3] = {rows[3][0], rows[3][1], rows[3][2]};
  double half_length = 0.0;
  for (int i = 0; i < 3; ++i) {
    if (!std::isfinite(low[i]) || !std::isfinite(high[i]) || high[i] < low[i]) return {};
    double projection = 0.0;
    for (int c = 0; c < 3; ++c) {
      centre[c] += rows[i][c] * (double(low[i]) + double(high[i])) * 0.5;
      projection += rows[i][c] * rows[2][c] / back_length;
    }
    half_length += std::abs(projection) * (double(high[i]) - double(low[i])) * 0.5;
  }
  if (!(half_length >= 0.4 && half_length <= 12.0)) return {};
  for (int c = 0; c < 3; ++c) {
    if (!std::isfinite(centre[c])) return {};
    out.centre[c] = float(centre[c]);
    out.back[c] = float(rows[2][c] / back_length);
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
  const float move = std::max(0.0f, body.half_length + 0.01f - sign * AlongBody(body, position));
  for (int c = 0; c < 3; ++c) {
    direction[c] = sign * body.back[c];
    position[c] += move * direction[c];
  }
}

}  // namespace mcla::gpu::car_lamp_body
