#pragma once
// ===========================================================================
// MCLA GPU renderer -- the player's windows and the city's sun trace: the rules the host and the test share
// ===========================================================================
// The player's glass is drawn blended after the world and writes the main depth, so the depth at a window pixel is the pane itself; the G-buffer rule clears its planes there (the pane's variant writes no data). The city's sun trace
// (hlsl/city_rt_shadow_cs.hlsl) takes every vehicle pixel for a receiver, and its rays from a window pixel meet the car's own roof and pillars and the buildings beside it; the result is
// multiplied onto the window, which the picture shows as a flat tint, so the pause menu and the photo mode showed straight bands on the glass. A vehicle pixel behind a window is therefore
// left out of the trace (it keeps the car image's value, as where vehicles are not receivers) when it is the player's cabin: hlsl/city_rt_pane.hlsli is the decision, in HLSL that C++ reads too.
//
// This header has the numbers it shares with the host and the host's half of the rule: the player's car's own box (its frame, the body's axes, not the view's), whether it can be used this
// frame, and the words the push block carries it in.
// ===========================================================================

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "car_rt_scene_rules.h"

namespace mcla::gpu::city_rt_pane {

// The primary ray's numbers are the glass reflection pass's (car_rt_scene_rules.h: a pane is looked for the same way in both; hlsl/city_rt_pane.hlsli has its own copy, held to these by the test).
inline constexpr float kTMin = car_rt_rules::kPrimaryTMin;        // m: the primary ray starts this far from the camera
inline constexpr float kSlack = car_rt_rules::kDepthSlack;        // m: the window may be this far behind the pixel's depth ...
inline constexpr float kSlackRel = car_rt_rules::kDepthSlackRel;  // ... plus this share of it
inline constexpr float kBoxPad = 0.05f;                        // m: the player's box is this much larger for the pixel's surface (the depth image's own error)

// How far the primary ray is cast for a pixel at depth t.
inline float Reach(float t) { return t * (1.0f + kSlackRel) + kSlack; }

// The player's car's own box: where the body is and how it is turned, in the frame's view space (x right, y up, z forward; the camera at the origin). A box aligned with the view's axes
// is up to 2.3 m wider than a 4.5 x 1.8 m body turned 45 degrees, so the cabin test and the camera test use the body's own axes instead.
struct Frame {
  bool valid = false;      // some part of the car has a box
  bool complete = true;    // false if a part of the car has no mesh bounds (the box then holds that part's origin alone and may be too small)
  float centre[3] = {};
  float half[3] = {};      // half the box's size along each of its axes
  float axes[3][3] = {};   // axes[i]: the box's i-th axis in view space, a unit vector; the three are a right-handed set
};

// A part of the car, as the scene lists it: its 3x4 in view space (the translation in column 3), its mesh's box in model space, and whether it is a tyre.
struct Part {
  float transform[3][4] = {};
  float lo[3] = {};
  float hi[3] = {};
  bool has_bounds = false;
  bool tyre = false;
};

namespace detail {
inline float Dot(const float (&a)[3], const float (&b)[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// What the part's mesh box measures in the view: its volume in the model's own units times the transform's volume scale (the determinant of its 3x3).
inline float ViewVolume(const Part& part) {
  const float(&m)[3][4] = part.transform;
  const float det = m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
  const float volume = std::max(part.hi[0] - part.lo[0], 0.0f) * std::max(part.hi[1] - part.lo[1], 0.0f) * std::max(part.hi[2] - part.lo[2], 0.0f);
  return volume * std::fabs(det);
}
}  // namespace detail

// The car's frame from its parts: the body's own axes (the part that measures the most in the view, of those that are no tyre: its transform's columns, made orthonormal) and the box of every
// part in them, the eight corners of each mesh box (a wheel turned by the steering or its spin only widens it by what it sticks out). Invalid for no part that is no tyre and has a box (the
// car's body is not listed: a steered wheel's axes are no stand-in), or a body transform that is not a rotation.
inline Frame MakeFrame(const Part* parts, size_t count) {
  Frame frame;
  const Part* body = nullptr;
  float best = -1.0f;
  for (size_t i = 0; i < count; ++i) {
    const Part& part = parts[i];
    if (!part.has_bounds || part.tyre) continue;
    const float volume = detail::ViewVolume(part);
    if (volume > best) {
      best = volume;
      body = &part;
    }
  }
  for (size_t i = 0; i < count; ++i) {
    if (!parts[i].has_bounds) frame.complete = false;
  }
  if (!body) {
    frame.complete = false;
    return frame;
  }
  float column[3][3];
  for (int c = 0; c < 3; ++c) {
    for (int r = 0; r < 3; ++r) column[c][r] = body->transform[r][c];
  }
  float (&a0)[3] = frame.axes[0];
  float (&a1)[3] = frame.axes[1];
  float (&a2)[3] = frame.axes[2];
  const float length0 = std::sqrt(detail::Dot(column[0], column[0]));
  if (!(length0 > 1e-6f) || !std::isfinite(length0)) {
    frame.complete = false;
    return frame;
  }
  for (int r = 0; r < 3; ++r) a0[r] = column[0][r] / length0;
  const float along = detail::Dot(column[1], a0);
  float rest[3];
  for (int r = 0; r < 3; ++r) rest[r] = column[1][r] - along * a0[r];
  const float length1 = std::sqrt(detail::Dot(rest, rest));
  if (!(length1 > 1e-6f) || !std::isfinite(length1)) {
    frame.complete = false;
    return frame;
  }
  for (int r = 0; r < 3; ++r) a1[r] = rest[r] / length1;
  a2[0] = a0[1] * a1[2] - a0[2] * a1[1];
  a2[1] = a0[2] * a1[0] - a0[0] * a1[2];
  a2[2] = a0[0] * a1[1] - a0[1] * a1[0];
  float lo[3] = {};
  float hi[3] = {};
  bool any = false;
  const auto add = [&](const float (&p)[3]) {
    for (int a = 0; a < 3; ++a) {
      const float v = detail::Dot(frame.axes[a], p);
      lo[a] = any ? std::min(lo[a], v) : v;
      hi[a] = any ? std::max(hi[a], v) : v;
    }
    any = true;
  };
  for (size_t i = 0; i < count; ++i) {
    const Part& part = parts[i];
    if (!part.has_bounds) {
      const float origin[3] = {part.transform[0][3], part.transform[1][3], part.transform[2][3]};
      add(origin);
      continue;
    }
    for (int corner = 0; corner < 8; ++corner) {
      const float p[3] = {(corner & 1) ? part.hi[0] : part.lo[0], (corner & 2) ? part.hi[1] : part.lo[1], (corner & 4) ? part.hi[2] : part.lo[2]};
      float q[3];
      for (int r = 0; r < 3; ++r) q[r] = part.transform[r][0] * p[0] + part.transform[r][1] * p[1] + part.transform[r][2] * p[2] + part.transform[r][3];
      add(q);
    }
  }
  for (int r = 0; r < 3; ++r) frame.centre[r] = 0.0f;
  for (int a = 0; a < 3; ++a) {
    const float middle = 0.5f * (lo[a] + hi[a]);
    frame.half[a] = 0.5f * (hi[a] - lo[a]);
    for (int r = 0; r < 3; ++r) frame.centre[r] += frame.axes[a][r] * middle;
  }
  frame.valid = true;
  return frame;
}

// Whether the point is inside the frame's box padded by `pad`.
inline bool Inside(const float (&p)[3], const Frame& frame, float pad) {
  const float d[3] = {p[0] - frame.centre[0], p[1] - frame.centre[1], p[2] - frame.centre[2]};
  for (int a = 0; a < 3; ++a) {
    if (!(std::fabs(detail::Dot(frame.axes[a], d)) <= frame.half[a] + pad)) return false;
  }
  return true;
}

// Whether the frame's window rule is on: the car's box is known (a box of every part: `complete`) and sound, and the camera, the view space's origin, is strictly outside it. From the cockpit
// the glass is in front of the world and the car's own parts seen through it (the hood, the mirrors) are paint to trace; there is no cabin to hide.
inline bool CabinFrameUsable(const Frame& frame) {
  if (!frame.valid || !frame.complete) return false;
  for (int a = 0; a < 3; ++a) {
    if (!std::isfinite(frame.centre[a]) || !std::isfinite(frame.half[a]) || frame.half[a] < 0.0f) return false;
    for (int r = 0; r < 3; ++r) {
      if (!std::isfinite(frame.axes[a][r])) return false;
    }
  }
  const float origin[3] = {0.0f, 0.0f, 0.0f};
  return !Inside(origin, frame, 0.0f);
}

// The four words after the box's centre in the push block: the box's half sizes y and z as float bits, and the rotation that turns the box's axes into view space as a quaternion
// (x, y, z, w; w not negative) in four signed 16 bit values, x and y in the third word, z and w in the fourth, low half first (hlsl/city_rt_pane.hlsli PaneFrameFromWords).
struct PushWords {
  float centre_half_x[4];  // the centre, and half the size along the first axis
  uint32_t words[4];
};

inline uint32_t Snorm16(float value) {
  const float clamped = std::min(1.0f, std::max(-1.0f, value));
  const int32_t scaled = int32_t(std::lround(clamped * 32767.0f));
  return uint32_t(scaled) & 0xFFFFu;
}

inline PushWords Pack(const Frame& frame) {
  PushWords out = {};
  for (int r = 0; r < 3; ++r) out.centre_half_x[r] = frame.centre[r];
  out.centre_half_x[3] = frame.half[0];
  std::memcpy(&out.words[0], &frame.half[1], sizeof(float));
  std::memcpy(&out.words[1], &frame.half[2], sizeof(float));
  // the rotation matrix R has the axes as its columns: R[row][column] = axes[column][row]
  const auto m = [&](int row, int column) { return frame.axes[column][row]; };
  float x, y, z, w;
  const float trace = m(0, 0) + m(1, 1) + m(2, 2);
  if (trace > 0.0f) {
    const float s = std::sqrt(trace + 1.0f) * 2.0f;
    w = 0.25f * s;
    x = (m(2, 1) - m(1, 2)) / s;
    y = (m(0, 2) - m(2, 0)) / s;
    z = (m(1, 0) - m(0, 1)) / s;
  } else if (m(0, 0) > m(1, 1) && m(0, 0) > m(2, 2)) {
    const float s = std::sqrt(1.0f + m(0, 0) - m(1, 1) - m(2, 2)) * 2.0f;
    w = (m(2, 1) - m(1, 2)) / s;
    x = 0.25f * s;
    y = (m(0, 1) + m(1, 0)) / s;
    z = (m(0, 2) + m(2, 0)) / s;
  } else if (m(1, 1) > m(2, 2)) {
    const float s = std::sqrt(1.0f + m(1, 1) - m(0, 0) - m(2, 2)) * 2.0f;
    w = (m(0, 2) - m(2, 0)) / s;
    x = (m(0, 1) + m(1, 0)) / s;
    y = 0.25f * s;
    z = (m(1, 2) + m(2, 1)) / s;
  } else {
    const float s = std::sqrt(1.0f + m(2, 2) - m(0, 0) - m(1, 1)) * 2.0f;
    w = (m(1, 0) - m(0, 1)) / s;
    x = (m(0, 2) + m(2, 0)) / s;
    y = (m(1, 2) + m(2, 1)) / s;
    z = 0.25f * s;
  }
  if (w < 0.0f) {
    x = -x;
    y = -y;
    z = -z;
    w = -w;
  }
  const float norm = std::sqrt(x * x + y * y + z * z + w * w);
  x /= norm;
  y /= norm;
  z /= norm;
  w /= norm;
  out.words[2] = Snorm16(x) | (Snorm16(y) << 16);
  out.words[3] = Snorm16(z) | (Snorm16(w) << 16);
  return out;
}

// What the host puts in the push block for the frame: the rule's words and `flag` where the rule is switched on (`enabled`: the hidden setting) and the frame is usable, zeros and 0 where it is not.
// city_rt_shadow.cpp ors the result into the push's flags.
inline uint32_t FillPush(bool enabled, const Frame& frame, float (&centre_half_x)[4], uint32_t (&words)[4], uint32_t flag) {
  const bool usable = enabled && CabinFrameUsable(frame);
  const PushWords packed = usable ? Pack(frame) : PushWords{};
  std::memcpy(centre_half_x, packed.centre_half_x, sizeof(centre_half_x));
  std::memcpy(words, packed.words, sizeof(words));
  return usable ? flag : 0u;
}

}  // namespace mcla::gpu::city_rt_pane
