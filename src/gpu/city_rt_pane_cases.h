#pragma once
// The cases of the player's windows rule (hlsl/city_rt_pane.hlsli PaneSeenThrough) with their known answers, shared by city_rt_pane_test.cpp (the shader's text compiled as C++) and
// city_rt_pane_warp_test.cpp (the same text run as a compute shader on the D3D12 software adapter). The answers are decided here by what each case is, not computed by the rule.
//
// The scene: the player's car seen from behind and to the side, its box 1.8 m wide, 1.4 m high and 4.5 m long, 5 m to 9.5 m in front of the camera (view space: x right, y up, z forward;
// the camera at the origin). A pixel's surface is given in the box's own axes (from the box's centre), so that a case says what it is: the cabin, 0.3 m outside the long side, ... A window
// of the car is on the primary ray in front of the surface. The cars turned 30 and 45 degrees have the same size; their boxes are not aligned with the view's axes.
//
// The picture: 1280 x 720, the lens's tangents of the half field of view 0.5 and 0.28125, the frame's jitter (0.3, -0.2) pixels. A case's pixel is the one whose position is nearest to the
// surface's projection; the ray a pixel casts and its reach are known from the picture alone (computed here in double, not by the shader's formulas).

#include <cmath>
#include <cstdint>

#include "city_rt_pane_rules.h"

namespace city_rt_pane_cases {

inline constexpr uint32_t kSeeThrough = 0x400;  // CAR_RT_FLAG_SEE_THROUGH
inline constexpr uint32_t kBody = 0x01;         // CAR_RT_MASK_BODY
inline constexpr uint32_t kGlass = 0x02;        // CAR_RT_MASK_GLASS
inline constexpr uint32_t kAfterWorld = 0x100;  // CAR_RT_FLAG_AFTER_WORLD

inline constexpr float kWidth = 1280.0f;
inline constexpr float kHeight = 720.0f;
inline constexpr float kTanX = 0.5f;
inline constexpr float kTanY = 0.28125f;
inline constexpr float kJitterX = 0.3f;
inline constexpr float kJitterY = -0.2f;

// A box: its centre in view space, its half sizes, and how it is turned (degrees): yaw about the view's up axis (positive turns the car's front, its +z, towards the view's +x), then pitch about
// the view's x, then roll about the box's own z, applied in the order roll, pitch, yaw to the box's axes.
struct Box {
  float centre[3];
  float half[3];
  float yaw;
  float pitch;
  float roll;
};

// What the primary ray through the pixel meets: a part of the player's car (`hit`) at a distance that is `value` more than the pixel's depth (relative) or `value` itself, with the instance's flags.
struct Ray {
  bool hit;
  float value;
  bool relative;
  uint32_t flags;
};
constexpr Ray Window(float more, uint32_t flags = kSeeThrough) { return {true, more, true, flags}; }
constexpr Ray HitAt(float distance, uint32_t flags) { return {true, distance, false, flags}; }
constexpr Ray Nothing() { return {false, 0.0f, true, 0}; }
// the ray met nothing, but the last pixel's distance and flags are left over in the inputs
constexpr Ray Stale() { return {false, -0.5f, true, kSeeThrough}; }

struct Case {
  const char* name;
  bool usable;       // the camera is outside the car and its box is known (the host's CabinFrameUsable of the box)
  Box box;
  float local[3];    // the pixel's surface in the box's axes, from its centre
  Ray ray;
  bool casts;        // the pixel is inside the box padded by 0.05 m and the rule is on: the primary ray is cast (and not otherwise)
  bool expected;     // the pixel is the cabin behind a window: not traced
};

inline constexpr Box kAligned = {{0.0f, 0.1f, 7.25f}, {0.9f, 0.7f, 2.25f}, 0.0f, 0.0f, 0.0f};
inline constexpr Box kYaw30 = {{0.4f, 0.1f, 7.5f}, {0.9f, 0.7f, 2.25f}, 30.0f, 0.0f, 0.0f};
inline constexpr Box kYaw45 = {{0.4f, 0.1f, 7.5f}, {0.9f, 0.7f, 2.25f}, 45.0f, 0.0f, 0.0f};
inline constexpr Box kTilted = {{0.2f, 0.1f, 7.5f}, {0.9f, 0.7f, 2.25f}, 20.0f, 8.0f, 6.0f};
inline constexpr Box kCockpit = {{0.0f, 0.1f, 1.25f}, {0.9f, 0.7f, 2.25f}, 0.0f, 0.0f, 0.0f};  // the camera is inside it

inline constexpr Case kCases[] = {
    // the cabin behind a window, whatever else the window's draw has in its flags
    {"cabin behind a window (the pause menu's quarter window)", true, kAligned, {0.2f, 0.2f, -0.75f}, Window(-0.5f, kSeeThrough | kBody), true, true},
    {"cabin behind a window of the glass mask", true, kAligned, {0.2f, 0.2f, -0.75f}, Window(-0.5f, kSeeThrough | kGlass | kAfterWorld), true, true},
    {"the flag alone", true, kAligned, {-0.5f, -0.1f, -0.25f}, Window(-1.0f), true, true},
    {"a window at the pixel's own depth", true, kAligned, {0.2f, 0.2f, -0.75f}, Window(0.0f), true, true},
    {"a window a hair behind the depth (the stored float)", true, kAligned, {0.2f, 0.2f, -0.75f}, Window(0.08f), true, true},
    // not the cabin, or not behind a window: traced as before
    {"the camera is inside the car (the cockpit): the hood through the windscreen", false, kCockpit, {0.0f, -0.3f, 0.75f}, Window(-1.2f), false, false},
    {"no part of the car on the ray: an open window", true, kAligned, {0.2f, 0.2f, -0.75f}, Nothing(), true, false},
    {"no part of the car on the ray, with the last pixel's distance and flags left over", true, kAligned, {0.2f, 0.2f, -0.75f}, Stale(), true, false},
    {"the nearest part is paint, not a window", true, kAligned, {0.2f, 0.2f, -0.75f}, Window(0.0f, kBody), true, false},
    {"the nearest part is a lamp lens (glass mask, no see-through flag)", true, kAligned, {0.2f, 0.2f, -0.75f}, Window(-0.1f, kGlass | kAfterWorld), true, false},
    {"the flag's neighbour bit", true, kAligned, {0.2f, 0.2f, -0.75f}, Window(-0.5f, 0x200), true, false},
    {"the window lies well behind the pixel's surface (the far side's glass over a door panel)", true, kAligned, {0.2f, 0.2f, -1.25f}, Window(0.5f), true, false},
    {"the window lies just beyond the reach", true, kAligned, {0.2f, 0.2f, -0.75f}, Window(0.09f), true, false},
    {"a hit closer than the ray's start", true, kAligned, {0.2f, 0.2f, -0.75f}, HitAt(0.0005f, kSeeThrough), true, false},
    // another car, the road and the buildings seen through the windows lie outside the player's box
    {"another car seen through the windows (12 m)", true, kAligned, {0.2f, 0.2f, 4.75f}, HitAt(6.0f, kSeeThrough), false, false},
    {"another car beside the player's, through the side window", true, kAligned, {2.4f, 0.2f, -0.75f}, Window(-0.5f), false, false},
    {"a surface above the car's box", true, kAligned, {0.2f, 1.4f, -0.25f}, Window(-1.0f), false, false},
    {"a surface in front of the box (nearer than the car's front)", true, kAligned, {0.2f, 0.2f, -3.25f}, Window(-0.1f), false, false},
    // the padding of the box
    {"just inside the box's padding", true, kAligned, {0.2f, 0.2f, 2.29f}, Window(-0.54f), true, true},
    {"just outside the box's padding", true, kAligned, {0.2f, 0.2f, 2.31f}, Window(-0.54f), false, false},
    {"just outside the padding on x", true, kAligned, {-0.96f, 0.2f, -0.25f}, Window(-1.0f), false, false},
    {"just outside the padding on y (below)", true, kAligned, {0.2f, -0.76f, -0.25f}, Window(-1.0f), false, false},
    // the car turned: the box is not aligned with the view's axes
    {"turned 45 degrees: the cabin behind a window", true, kYaw45, {0.2f, 0.2f, -0.3f}, Window(-0.5f), true, true},
    {"turned 45 degrees: 0.3 m beyond the long side (inside the view-aligned box)", true, kYaw45, {1.2f, 0.2f, 0.5f}, Window(-0.5f), false, false},
    {"turned 45 degrees: 0.3 m beyond the end", true, kYaw45, {0.0f, 0.2f, 2.55f}, Window(-0.5f), false, false},
    {"turned 45 degrees: a corner, inside", true, kYaw45, {0.8f, 0.2f, 2.2f}, Window(-0.5f), true, true},
    {"turned 45 degrees: inside the long side's padding", true, kYaw45, {0.94f, 0.2f, 0.5f}, Window(-0.5f), true, true},
    {"turned 45 degrees: outside the long side's padding", true, kYaw45, {0.97f, 0.2f, 0.5f}, Window(-0.5f), false, false},
    {"turned 30 degrees: the cabin behind a window", true, kYaw30, {-0.3f, 0.2f, 0.4f}, Window(-0.5f), true, true},
    {"turned 30 degrees: another car 0.6 m beside the long side, through the window", true, kYaw30, {-1.5f, 0.2f, -0.6f}, Window(-0.5f), false, false},
    {"turned 30 degrees: a surface beyond the car's end, seen through the windows", true, kYaw30, {0.2f, 0.2f, 3.0f}, Window(-0.5f), false, false},
    {"pitched and rolled: the cabin behind a window", true, kTilted, {0.3f, 0.1f, 0.2f}, Window(-0.5f), true, true},
    {"pitched and rolled: 0.3 m above the roof", true, kTilted, {0.3f, 1.0f, 0.2f}, Window(-0.5f), false, false},
    {"pitched and rolled: 0.3 m beyond the long side", true, kTilted, {-1.2f, 0.1f, 0.2f}, Window(-0.5f), false, false},
};
inline constexpr int kCaseCount = int(sizeof(kCases) / sizeof(kCases[0]));

// The ray's reach for a depth: the depth, its share and the slack.
struct Reach {
  float t;
  float reach;
};
inline constexpr Reach kReaches[] = {{0.5f, 0.525f}, {2.0f, 2.04f}, {6.5f, 6.585f}, {40.0f, 40.42f}, {250.0f, 252.52f}};
inline constexpr int kReachCount = int(sizeof(kReaches) / sizeof(kReaches[0]));

// ---------------------------------------------------------------------------------------------------------------------------------------------------------------- a case made ready
// What a test hands the decision for a case, and what the decision must ask the ray for.
struct Prepared {
  mcla::gpu::city_rt_pane::Frame frame;
  mcla::gpu::city_rt_pane::PushWords words;
  float pixel[2];      // the pixel's centre, in pixels
  float t;             // the pixel's depth
  float surface[3];    // the surface in view space the pixel's position and depth give
  float want_direction[3];
  float want_reach;
  bool hit;
  float hit_t;
  uint32_t hit_flags;
};

inline void Multiply(const double (&r)[3][3], const double (&v)[3], double (&out)[3]) {
  for (int i = 0; i < 3; ++i) out[i] = r[i][0] * v[0] + r[i][1] * v[1] + r[i][2] * v[2];
}

// The rotation of a box: columns are its axes in view space.
inline void Rotation(const Box& box, double (&r)[3][3]) {
  const double pi = 3.14159265358979323846;
  const double yaw = box.yaw * pi / 180.0, pitch = box.pitch * pi / 180.0, roll = box.roll * pi / 180.0;
  const double cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch), cr = std::cos(roll), sr = std::sin(roll);
  const double ry[3][3] = {{cy, 0, sy}, {0, 1, 0}, {-sy, 0, cy}};
  const double rx[3][3] = {{1, 0, 0}, {0, cp, -sp}, {0, sp, cp}};
  const double rz[3][3] = {{cr, -sr, 0}, {sr, cr, 0}, {0, 0, 1}};
  double a[3][3], b[3][3];
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) {
      a[i][j] = rx[i][0] * rz[0][j] + rx[i][1] * rz[1][j] + rx[i][2] * rz[2][j];
    }
  }
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) {
      b[i][j] = ry[i][0] * a[0][j] + ry[i][1] * a[1][j] + ry[i][2] * a[2][j];
    }
  }
  for (int i = 0; i < 3; ++i) {
    for (int j = 0; j < 3; ++j) r[i][j] = b[i][j];
  }
}

inline mcla::gpu::city_rt_pane::Frame FrameOf(const Box& box) {
  mcla::gpu::city_rt_pane::Frame frame;
  double r[3][3];
  Rotation(box, r);
  frame.valid = true;
  frame.complete = true;
  for (int i = 0; i < 3; ++i) {
    frame.centre[i] = box.centre[i];
    frame.half[i] = box.half[i];
    for (int row = 0; row < 3; ++row) frame.axes[i][row] = float(r[row][i]);
  }
  return frame;
}

inline Prepared Prepare(const Case& c) {
  Prepared out = {};
  out.frame = FrameOf(c.box);
  out.words = mcla::gpu::city_rt_pane::Pack(out.frame);
  double r[3][3];
  Rotation(c.box, r);
  const double local[3] = {c.local[0], c.local[1], c.local[2]};
  double offset[3];
  Multiply(r, local, offset);
  const double p[3] = {c.box.centre[0] + offset[0], c.box.centre[1] + offset[1], c.box.centre[2] + offset[2]};
  const double t = p[2];
  const double uv_x = (p[0] / (double(kTanX) * t) + 1.0) * 0.5;
  const double uv_y = (1.0 - p[1] / (double(kTanY) * t)) * 0.5;
  const double pixel_x = std::floor(uv_x * kWidth - kJitterX);  // the pixel whose centre plus the jitter is nearest the position
  const double pixel_y = std::floor(uv_y * kHeight - kJitterY);
  out.pixel[0] = float(pixel_x + 0.5);
  out.pixel[1] = float(pixel_y + 0.5);
  out.t = float(t);
  const double sx = (double(out.pixel[0]) + kJitterX) / kWidth, sy = (double(out.pixel[1]) + kJitterY) / kHeight;
  out.surface[0] = float((sx * 2.0 - 1.0) * kTanX * t);
  out.surface[1] = float((1.0 - sy * 2.0) * kTanY * t);
  out.surface[2] = float(t);
  out.want_direction[0] = float((sx * 2.0 - 1.0) * kTanX);
  out.want_direction[1] = float((1.0 - sy * 2.0) * kTanY);
  out.want_direction[2] = 1.0f;
  out.want_reach = float(t * 1.01 + 0.02);
  out.hit = c.ray.hit;
  out.hit_t = float(c.ray.relative ? t + c.ray.value : c.ray.value);
  out.hit_flags = c.ray.flags;
  return out;
}

}  // namespace city_rt_pane_cases
