#pragma once
// The pure part of mouse look on the gameplay cameras (camBoomCS): no SDK, no guest memory, so larecomp_camera_orbit_test
// (camera_orbit_test.cpp) runs it without the game, on synthetic cases and on a recording of real frames (cam_orbit_record).
// The runtime half is camera_look.cpp (Hook_CameraBoomLook).
//
// ---------------------------------------------------------------------------------------------------------------------------------------
// WHY THE OLD LOOK TURNED ABOUT THE BONNET OR THE BOOT
//   The look used to turn the finished view matrix at sub_8220AA68. That matrix carries no pivot, so the point it orbited was guessed:
//   7.5 units along the view line from the camera (cam_freelook_orbit). The chase cameras do not sit 7.5 units from the car: each boom
//   (near, far, the speed pull-back) has its own distance, and the view line points at a look-at target ahead of and above the car, not at its
//   middle. So the guessed centre landed in front of the car (the bonnet) or behind it (the boot), and changed with the boom and the speed.
//   The bumper camera was worse: it is mounted on the car, and a rig number list decided whether it orbited, so it could swing 7.5 units out.
//
// WHAT RUNS NOW
//   camBoomCS::Update (sub_82320298) builds the camera position and its look-at target in the car's own frame, runs its own lookaround
//   (cs+452/456, the right stick) and then a rate limit (cs+656, at most tune+128 units/s per axis against last frame's cs+416/432). Right
//   after the limiter has stored both points (0x82321274) they are still in v127 and v62, and the game's pivot is one load away: the car's
//   middle (*(car+368)+32) for the chase booms, the camera itself when the boom is mounted (cs+668). The mouse turns both points there, so:
//     - the chase cameras orbit the car's own middle, at the boom's own distance, whatever it is this frame;
//     - the mounted cameras (bumper, cockpit) turn in place, like a head;
//     - the turn never reaches the limiter's history, so it follows the mouse at once instead of crawling there on a straight line
//       through the car (what the first version, turning before the limiter at 0x82320EA0, did);
//     - the view matrix (sub_82202EC0) and the camera collision (sub_8231FD60, cs+660) are still the game's, so the turned camera does
//       not pass through walls.
//
// THE ROTATIONS
//   Yaw turns about world Y, with the same sign as before (RotateY: x' = x cos + z sin, z' = -x sin + z cos), so the mouse turns the same way.
//   Pitch, orbiting: about the horizontal axis perpendicular to the arm pivot -> camera, so it never rolls the view; positive raises the camera
//   (the view looks further down at the car). In place: positive tips the view down. Both match the old look's signs.
//   The elevation limits only ever stop the mouse: a base camera that already sits outside them is never pushed, and yaw = pitch = 0 leaves
//   both points exactly as the game made them.
// ---------------------------------------------------------------------------------------------------------------------------------------

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>

namespace larecomp::camorbit {

struct V3 {
  float x = 0.0f, y = 0.0f, z = 0.0f;
};

inline V3 Add(const V3& a, const V3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 Sub(const V3& a, const V3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 Scale(const V3& a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float Dot(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float Len(const V3& a) { return std::sqrt(Dot(a, a)); }
inline float HorizLen(const V3& a) { return std::sqrt(a.x * a.x + a.z * a.z); }
inline bool Finite(const V3& a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }
inline V3 Cross(const V3& a, const V3& b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline V3 Normalize(const V3& a, const V3& fallback = {0.0f, 1.0f, 0.0f}) {
  const float len = Len(a);
  return len > 1.0e-5f ? Scale(a, 1.0f / len) : fallback;
}

// About world Y. The old look's convention (camera_look.cpp RotateY), so the mouse turns the view the same way it always did.
inline V3 RotY(const V3& v, float a) {
  const float c = std::cos(a), s = std::sin(a);
  return {v.x * c + v.z * s, v.y, -v.x * s + v.z * c};
}

// About a unit axis (Rodrigues).
inline V3 RotAxis(const V3& v, const V3& k, float a) {
  const float c = std::cos(a), s = std::sin(a);
  const float d = Dot(k, v);
  const V3 x{k.y * v.z - k.z * v.y, k.z * v.x - k.x * v.z, k.x * v.y - k.y * v.x};
  return {v.x * c + x.x * s + k.x * d * (1.0f - c), v.y * c + x.y * s + k.y * d * (1.0f - c), v.z * c + x.z * s + k.z * d * (1.0f - c)};
}

// The horizontal axis about which a positive angle RAISES `arm` (d/dt of the y component is |arm horizontal| > 0). Zero when the arm is vertical.
inline bool RaiseAxis(const V3& arm, V3& axis) {
  const float h = HorizLen(arm);
  if (!(h > 1.0e-4f)) return false;
  axis = {-arm.z / h, 0.0f, arm.x / h};
  return true;
}

// Elevation of `v` above the horizontal, in radians.
inline float Elevation(const V3& v) { return std::atan2(v.y, HorizLen(v)); }

// How far `delta` may move an elevation e0 inside [lo, hi]: never past a limit, and never further out if e0 is already outside one.
inline float LimitedDelta(float e0, float delta, float lo, float hi) {
  if (hi < lo) hi = lo;
  if (delta > 0.0f) return std::max(0.0f, std::min(e0 + delta, hi) - e0);
  if (delta < 0.0f) return std::min(0.0f, std::max(e0 + delta, lo) - e0);
  return 0.0f;
}

struct Params {
  float min_elev = -0.08f;      // orbit: lowest elevation of the camera above the pivot (cam_freelook_min_elev)
  float max_elev = 1.3f;        // orbit: highest (cam_freelook_max_elev)
  float view_pitch_limit = 1.3f;  // in place: how far the view may tip up or down from level
  float inplace_dist = 3.0f;    // a boom whose camera is closer than this to the pivot, horizontally, is mounted on the car
  float max_pivot_dist = 60.0f;  // a pivot further than this from the camera is not the car; orbit the look-at target instead
};

struct In {
  V3 pos;           // camera position, as the boom built it this frame
  V3 look;          // the look-at target
  V3 pivot;         // the game's pivot: the car's position (*(car+368)+32)
  bool mounted_flag = false;  // cs+668: the game's own "this boom is mounted" (its pivot is then the camera itself)
  int rig = -1;               // the camera view: 0 bumper and 1 cockpit turn in place, 2 to 4 chase and orbit; -1 goes by the distance
};

enum class Mode : int { Orbit = 0, InPlace = 1, OrbitLookAt = 2, Skipped = 3 };

struct Out {
  V3 pos;
  V3 look;
  V3 pivot_used;
  Mode mode = Mode::Skipped;
  float pitch_used = 0.0f;
};

inline Mode Classify(const In& in, const Params& p) {
  if (!Finite(in.pos) || !Finite(in.look)) return Mode::Skipped;
  if (in.mounted_flag || in.rig == 0 || in.rig == 1) return Mode::InPlace;
  if (!Finite(in.pivot) || Len(Sub(in.pos, in.pivot)) > p.max_pivot_dist) return Mode::OrbitLookAt;
  // A chase view orbits however short its arm is (CHASE CAMERA distance, a motorcycle).
  if (in.rig >= 2 && in.rig <= 4) return Mode::Orbit;
  if (HorizLen(Sub(in.pos, in.pivot)) < p.inplace_dist) return Mode::InPlace;
  return Mode::Orbit;
}

// Turns the camera and its look-at target about `pivot`: yaw about world Y, then pitch about the horizontal axis across the arm.
inline void OrbitAbout(const V3& pivot, V3& pos, V3& look, float yaw, float pitch, const Params& p, float& pitch_used) {
  V3 rel = Sub(pos, pivot), lrel = Sub(look, pivot);
  if (yaw != 0.0f) {
    rel = RotY(rel, yaw);
    lrel = RotY(lrel, yaw);
  }
  pitch_used = 0.0f;
  V3 axis;
  if (pitch != 0.0f && RaiseAxis(rel, axis)) {
    pitch_used = LimitedDelta(Elevation(rel), pitch, p.min_elev, p.max_elev);
    if (pitch_used != 0.0f) {
      rel = RotAxis(rel, axis, pitch_used);
      lrel = RotAxis(lrel, axis, pitch_used);
    }
  }
  pos = Add(pivot, rel);
  look = Add(pivot, lrel);
}

// Turns the view about the camera itself: the position stands, the look-at target swings round it. Positive pitch tips the view down.
inline void TurnInPlace(const V3& pos, V3& look, float yaw, float pitch, const Params& p, float& pitch_used) {
  V3 v = Sub(look, pos);
  if (yaw != 0.0f) v = RotY(v, yaw);
  pitch_used = 0.0f;
  V3 axis;
  if (pitch != 0.0f && RaiseAxis(v, axis)) {
    const float lim = std::fabs(p.view_pitch_limit);
    pitch_used = -LimitedDelta(Elevation(v), -pitch, -lim, lim);
    if (pitch_used != 0.0f) v = RotAxis(v, axis, -pitch_used);
  }
  look = Add(pos, v);
}

// How far the mouse may raise and lower an orbiting camera from where the game has it, inside the elevation limits, so that the
// accumulated angle never runs past what is shown.
inline void PitchRoom(const In& in, const Params& p, float limit, float& raise, float& lower) {
  raise = lower = limit;
  if (Classify(in, p) != Mode::Orbit) return;
  const float e0 = Elevation(Sub(in.pos, in.pivot));
  raise = std::clamp(p.max_elev - e0, 0.0f, limit);
  lower = std::clamp(e0 - p.min_elev, 0.0f, limit);
}

inline Out Apply(const In& in, float yaw, float pitch, const Params& p) {
  Out o;
  o.pos = in.pos;
  o.look = in.look;
  o.mode = Classify(in, p);
  switch (o.mode) {
    case Mode::Skipped:
      break;
    case Mode::InPlace:
      o.pivot_used = in.pos;
      TurnInPlace(in.pos, o.look, yaw, pitch, p, o.pitch_used);
      break;
    case Mode::Orbit:
      o.pivot_used = in.pivot;
      OrbitAbout(in.pivot, o.pos, o.look, yaw, pitch, p, o.pitch_used);
      break;
    case Mode::OrbitLookAt:
      o.pivot_used = in.look;
      OrbitAbout(in.look, o.pos, o.look, yaw, pitch, p, o.pitch_used);
      break;
  }
  return o;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The garage car-view orbit: a camera at `radius` from the car's middle `pivot`, aimed straight at it.
// Yaw is the angle of the arm about world Y (atan2(x, z), so positive turns the same way as RotY);
// elevation is above the horizontal (positive raises the camera). The camera rows are the game's
// right / up / back (forward = -back): right = normalize(forward x worldUp), up = right x forward.
// ---------------------------------------------------------------------------------------------------------------------------------------
struct AimedPose {
  V3 pos;
  V3 right;
  V3 up;
  V3 back;
};

// Elevation at which an arm of `radius` around `pivot` leaves the camera exactly `margin` above `floor_y`.
// Below this elevation the camera would enter the floor.
inline float FloorElevation(const V3& pivot, float radius, float floor_y, float margin) {
  if (!(radius > 1.0e-4f)) return 0.0f;
  const float s = (floor_y + margin - pivot.y) / radius;
  return std::asin(std::clamp(s, -1.0f, 1.0f));
}

inline AimedPose AimedOrbit(const V3& pivot, float radius, float yaw, float elevation) {
  const float ce = std::cos(elevation), se = std::sin(elevation);
  const float cy = std::cos(yaw), sy = std::sin(yaw);
  AimedPose out;
  out.pos = {pivot.x + radius * ce * sy, pivot.y + radius * se, pivot.z + radius * ce * cy};
  const V3 forward = Normalize(Sub(pivot, out.pos), {0.0f, 0.0f, 1.0f});
  out.right = Normalize(Cross(forward, {0.0f, 1.0f, 0.0f}), {1.0f, 0.0f, 0.0f});
  out.up = Cross(out.right, forward);
  out.back = Scale(forward, -1.0f);
  return out;
}

// The point the OLD look orbited, rebuilt from the same frame: `orbit` units from the camera along its view line (cam_freelook_orbit, 7.5).
// Only for the replay's comparison: how far from the car's middle the old "zero" sat on real frames.
inline V3 OldOrbitCentre(const V3& pos, const V3& look, float orbit) {
  const V3 v = Sub(look, pos);
  const float l = Len(v);
  if (!(l > 1.0e-4f)) return pos;
  return Add(pos, Scale(v, std::fabs(orbit) / l));
}

inline const char* ModeName(Mode m) {
  switch (m) {
    case Mode::Orbit: return "orbit";
    case Mode::InPlace: return "in-place";
    case Mode::OrbitLookAt: return "orbit-lookat";
    case Mode::Skipped: return "skipped";
  }
  return "?";
}

// The game's own car-view camera as a tick hands it over: where it is, and its third row (from the target back to the camera).
struct GarageRaw {
  V3 pos;
  V3 back;
};

struct GarageOrbit {
  bool ready = false;
  V3 pivot;
  float floor_y = 0.0f, radius = 0.0f, base_angle = 0.0f, base_elevation = 0.0f, yaw = 0.0f, elevation = 0.0f;
  // The lowest angle a latch of this view has seated at. A later re-latch keeps it, so the range never shrinks.
  float seated_elevation = 0.0f;
  bool seated_valid = false;
  // The game's own framing: the view line (a point on it and its direction) its camera was last accepted on, and the previous
  // pose and idle settle time used by the radius tracker and re-latch.
  V3 game_pos, game_back;
  V3 prev_raw_pos, prev_raw_back;
  bool prev_raw_valid = false;
  float idle_sync_time = 0.0f;
  bool raw_active = false;
  bool skip_idle_delta = false;
  bool zoom_before = false;
  float min_radius = 0.0f;
  bool game_valid = false;
};
inline constexpr float kGarageSettleSeconds = 0.15f;
// How high above its floor the camera may go. Doc's Garage (South Central) has a roof between 6.2 and 6.8 m up that is not in the physics
// level, so no ray finds it. Zoomed all the way out our arm is longer than the game's (8.6 m against 7.6), and raised it ends above that
// roof: a dark picture. 6.1 m is where the game's own camera stops there. The other garages have no limit of ours.
inline constexpr float kDocsGarageX = -53.6f, kDocsGarageZ = 1331.6f;  // its door, as the game's garage table has it
inline constexpr float kDocsGarageNear = 100.0f;                       // the car in the garage view is within this of the door
inline constexpr float kDocsGarageCameraHeight = 6.1f;
inline float GarageHeightLimit(const V3& pivot) {
  const float dx = pivot.x - kDocsGarageX, dz = pivot.z - kDocsGarageZ;
  return dx * dx + dz * dz < kDocsGarageNear * kDocsGarageNear ? kDocsGarageCameraHeight : std::numeric_limits<float>::infinity();
}
// No zoom takes our arm below this (or below where it latched, if that is nearer): inside it the camera is in the car.
inline constexpr float kGarageMinRadius = 3.0f;
// How far the game's camera may leave its view line, or turn from it, before it counts as a new framing. A zoom does neither.
inline constexpr float kGarageReframeOffset = 0.1f;
inline constexpr float kGarageReframeAngle = 0.02f;
// The dead zone the game's own cameras give the right stick (the garage's, sub_82251FD0, and photo mode's). A stick that rests a little off
// centre must not turn the view.
constexpr float kGarageStickDeadZone = 0.3f;
inline float GarageAxis(uint8_t byte) {
  const float v = std::clamp((float(byte) - 127.5f) / 127.0f, -1.0f, 1.0f);
  const float past = std::fabs(v) - kGarageStickDeadZone;
  return past > 0.0f ? std::copysign(past / (1.0f - kGarageStickDeadZone), v) : 0.0f;
}
// Any of the four pad records (64 bytes each; the right stick's two bytes at +18 and +19) has its right stick past the dead zone.
inline bool AnyPadRightStick(const uint8_t* records) {
    for (int pad = 0; pad < 4; ++pad)
        if (GarageAxis(records[64 * pad + 18]) != 0.0f || GarageAxis(records[64 * pad + 19]) != 0.0f) return true;
    return false;
}
inline void GarageSyncRaw(GarageOrbit& g, const GarageRaw& raw) {
  const float len = Len(raw.back);
  if (!Finite(raw.pos) || !Finite(raw.back) || !(len > 0.5f)) return;
  g.game_pos = raw.pos;
  g.game_back = Scale(raw.back, 1.0f / len);
  g.game_valid = true;
}

inline bool LatchGarageOrbit(GarageOrbit& g, const V3& pivot, float floor_y, const GarageRaw& raw) {
  if (!Finite(pivot) || !Finite(raw.pos)) return false;
  const V3 arm = Sub(raw.pos, pivot);
  const float radius = Len(arm);  // full 3D arm; AimedOrbit takes a 3D radius
  if (!(radius > 0.5f) || !std::isfinite(radius)) return false;
  const float elevation = Elevation(arm);
  const float seated = g.seated_valid ? std::min(g.seated_elevation, elevation) : elevation;
  g = GarageOrbit{}; g.ready = true; g.pivot = pivot; g.floor_y = floor_y; g.radius = radius;
  g.base_angle = std::atan2(arm.x, arm.z); g.base_elevation = seated; g.elevation = elevation;
  g.seated_elevation = seated; g.seated_valid = true;
  g.idle_sync_time = kGarageSettleSeconds;
  g.min_radius = std::min(radius, kGarageMinRadius);
  GarageSyncRaw(g, raw);
  return true;
}
// Turns the orbit by angles (the mouse's drag, by as far as it moved), within the same height limits as the stick.
inline void TurnGarageOrbit(GarageOrbit& g, float yaw, float elevation, float max_elevation = 0.773f, float floor_margin = 0.15f) {
  if (!g.ready) return;
  g.yaw += yaw;
  g.elevation += elevation;
  const float floor_elev = FloorElevation(g.pivot, g.radius, g.floor_y, floor_margin);
  const float min_elev = std::max(g.base_elevation, floor_elev);
  // The roof, where there is a limit: the angle that leaves the camera at that height, so it follows the zoom without a jump.
  const float roof_elev = std::asin(std::clamp((g.floor_y + GarageHeightLimit(g.pivot) - g.pivot.y) / g.radius, -1.0f, 1.0f));
  g.elevation = std::clamp(g.elevation, min_elev, std::max(std::min(max_elevation, roof_elev), min_elev));
}
inline void StepGarageOrbit(GarageOrbit& g, uint8_t rx, uint8_t ry, float dt,
                            float max_elevation = 0.773f, float floor_margin = 0.15f) {
  dt = std::clamp(dt, 0.0f, 0.1f);
  TurnGarageOrbit(g, GarageAxis(rx) * 3.66f * dt, -GarageAxis(ry) * 3.66f * dt, max_elevation, floor_margin);
}
inline AimedPose GaragePose(const GarageOrbit& g) {
  return AimedOrbit(g.pivot, g.radius, g.base_angle + g.yaw, g.elevation);
}

inline float WrapAngle(float a) {
  while (a > 3.14159265f) a -= 2.0f * 3.14159265f;
  while (a < -3.14159265f) a += 2.0f * 3.14159265f;
  return a;
}

// The game's own car-view framing changed (paint or part preview, another car) while the car anchor stayed the same.
// A zoom slides the game's camera along its own view line without turning it, so only a turned camera or one off that line is a new
// framing. The line is synced while the stick moves and for kGarageSettleSeconds (about 0.15 s of clamped frame time) after, then
// held, so a slow game re-frame accumulates past the thresholds.
inline bool GarageNeedsRelatch(const GarageOrbit& g, uint32_t old_entity, const V3& old_origin, const V3& old_up,
                               uint32_t entity, const V3& origin, const V3& up, const GarageRaw* raw) {
  if (!g.ready) return true;
  if (entity != old_entity) return true;
  if (Len(Sub(origin, old_origin)) > 0.05f) return true;
  if (Dot(up, old_up) < 0.999f) return true;
  if (raw && g.game_valid && Finite(raw->pos) && Finite(raw->back) && Len(raw->back) > 0.5f) {
    const V3 back = Scale(raw->back, 1.0f / Len(raw->back));
    if (Len(Sub(back, g.game_back)) > kGarageReframeAngle) return true;
    const V3 moved = Sub(raw->pos, g.game_pos);
    if (Len(Sub(moved, Scale(g.game_back, Dot(moved, g.game_back)))) > kGarageReframeOffset) return true;
  }
  return false;
}

inline const GarageRaw* GarageRawForRelatch(const GarageOrbit& g, bool idle, const GarageRaw& raw) {
  return idle && g.idle_sync_time >= kGarageSettleSeconds ? &raw : nullptr;
}

inline void GarageObserveRaw(GarageOrbit& g, const GarageRaw& raw, bool stick_active, float dt) {
  const float step = std::clamp(dt, 0.0f, 0.1f);
  if (stick_active) {
    g.idle_sync_time = 0.0f;
    g.raw_active = true;
    g.skip_idle_delta = false;
    GarageSyncRaw(g, raw);
    return;
  }
  g.skip_idle_delta = g.raw_active;
  g.raw_active = false;
  if (g.idle_sync_time < kGarageSettleSeconds) {
    GarageSyncRaw(g, raw);
    g.idle_sync_time += step;
  }
}

// Our radius moves by as much as the game's camera zoomed. A camera that stays aimed at its target changes its distance D to it by
// exactly Dot(pos1 - pos0, back0 + back1) / (1 + Dot(back0, back1)) between two ticks, which is its movement along the view line
// while nothing turns. So zooming in and out returns to the same radius at any angle.
// While the stick turns the camera (and for the one tick its pose lags the stick) that is followed only with a zoom input held: the
// game's target shifts a little with the angle, and turning alone must not move our camera.
inline bool GarageTrackRadius(GarageOrbit& g, const GarageRaw& raw, bool stick_active, bool zoom_input = false) {
  const float len = Len(raw.back);
  if (!Finite(raw.pos) || !Finite(raw.back) || !(len > 0.5f)) return false;
  const V3 back = Scale(raw.back, 1.0f / len);
  const bool turning = stick_active || g.skip_idle_delta;
  const bool zooming = zoom_input || g.zoom_before;
  if (g.prev_raw_valid && (!turning || zooming)) {
    const V3 prev_back = g.prev_raw_back;
    const float cos_turn = Dot(prev_back, back);
    if (cos_turn > 0.0f) {
      const float delta = Dot(Sub(raw.pos, g.prev_raw_pos), Add(prev_back, back)) / (1.0f + cos_turn);
      g.radius = std::max(g.min_radius, g.radius + delta);
    }
  }
  g.prev_raw_pos = raw.pos;
  g.prev_raw_back = back;
  g.prev_raw_valid = true;
  g.zoom_before = zoom_input;
  return true;
}

// A car-local middle must sit inside the body: above the floor and within the car's footprint.
inline bool GaragePivotLocalValid(const V3& local) {
  return std::isfinite(local.x) && std::isfinite(local.y) && std::isfinite(local.z) &&
         local.y > 0.2f && local.y < 2.0f && std::fabs(local.x) < 1.5f && std::fabs(local.z) < 1.5f;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The player's own placement of the gameplay cameras (CHASE CAMERA and COCKPIT CAMERA in the pause menu). Same frame as above: the car's,
// Y up, metres. All neutral values leave both points bit for bit as the game made them.
// ---------------------------------------------------------------------------------------------------------------------------------------
// The classes (vtable addresses) of the player camera's states that matter for the field of view. The game takes the field from the
// active state.
inline constexpr uint32_t kCamStatePolar = 0x820CA424;         // camPolarCS: the garage and the showroom, and the pre-race grid
inline constexpr uint32_t kCamStatePolarCollide = 0x8204484C;  // camPolarCollideCS
inline constexpr uint32_t kCamStateMcPolar = 0x820446D4;       // mcPolarCS
inline constexpr uint32_t kCamStateBlend = 0x820CA3B4;         // camTransitionCS: the move from one state to another

// The orbit cameras keep the game's field of view. The garage films the car with the same player camera, still numbered as the view
// the player drove with, and only the state says so; scaled, its menu (a card inside that view) gets too small to read. Every other
// state takes the player's setting.
inline bool CameraStateKeepsGameFov(uint32_t state) {
  return state == kCamStatePolar || state == kCamStatePolarCollide || state == kCamStateMcPolar;
}

// The active state. While it is a move between two others, `from`, `to` and `weight` are theirs: the game's field of view is
// from + (to - from) * weight.
struct CameraStateFacts {
  uint32_t state = 0;
  uint32_t from = 0;
  uint32_t to = 0;
  float weight = 0.0f;
};

// The field of view scale for the camera that is about to be drawn. The game numbers its cameras: 0 the bumper view, 1 the cockpit,
// 2 to 4 the chase views, 5 cutscenes, 6 menus and photo mode. Only the cockpit and chase views take the player's settings.
inline double FovScaleForNumber(int camera, double cockpit, double chase) {
  if (camera == 1) return cockpit;
  if (camera >= 2 && camera <= 4) return chase;
  return 1.0;
}

// The same, with the state: a move between two states goes from the one's scale to the other's by the weight the game moves the field
// by, so that it starts and ends on exactly what those two draw by themselves.
inline double FovScaleForCamera(int camera, const CameraStateFacts& facts, double cockpit, double chase) {
  const double set = FovScaleForNumber(camera, cockpit, chase);
  const auto of = [set](uint32_t state) { return CameraStateKeepsGameFov(state) ? 1.0 : set; };
  if (facts.state != kCamStateBlend) return of(facts.state);
  const double weight = facts.weight > 0.0f ? std::min(static_cast<double>(facts.weight), 1.0) : 0.0;
  const double from = of(facts.from), to = of(facts.to);
  return from == to ? from : from + (to - from) * weight;
}

// The field of view to draw. The pause screen's shot of the car keeps the number of the view it was opened from, and the game moves
// into and out of it by blending: fov = driving + (shot_fov - driving) * shot_weight. The player's scale belongs to the driving end of
// that blend only, so the result is scale * driving + (shot_fov - scale * driving) * shot_weight: the set angle at weight 0, the
// game's own shot at weight 1, and no step of its own in between. `fov` is the game's blended value.
inline double FovForView(double fov, double scale, double shot_weight, double shot_fov) {
  if (scale == 1.0) return fov;
  if (!(shot_weight > 0.0)) return fov * scale;
  if (shot_weight >= 1.0) return fov;
  return fov * scale - (scale - 1.0) * shot_fov * shot_weight;
}

struct ChaseAdjust {
  float distance = 1.0f;  // multiplies the flat arm from the car's middle to the camera
  float height = 0.0f;    // raises the camera
  float aim = 0.0f;       // raises the point it looks at
};

inline bool ApplyChaseAdjust(V3& pos, V3& look, const V3& pivot, const ChaseAdjust& a) {
  if (a.distance == 1.0f && a.height == 0.0f && a.aim == 0.0f) return false;
  if (!Finite(pos) || !Finite(look) || !Finite(pivot)) return false;
  if (a.distance != 1.0f) {
    pos.x = pivot.x + (pos.x - pivot.x) * a.distance;
    pos.z = pivot.z + (pos.z - pivot.z) * a.distance;
  }
  pos.y += a.height;
  look.y += a.aim;
  return true;
}

// The lowest eye the cockpit takes: the game's own. Any lower and the view shows the cut ends of the driver's arms.
inline constexpr float kCockpitLowestHeight = 0.0f;

struct CockpitAdjust {
  float height = 0.0f;   // the eye, up
  float forward = 0.0f;  // the eye, along the view
  float side = 0.0f;     // the eye, to the right of the view
  float tilt = 0.0f;     // radians, positive looks further up
};

inline bool ApplyCockpitAdjust(V3& pos, V3& look, const CockpitAdjust& a) {
  if (a.height == 0.0f && a.forward == 0.0f && a.side == 0.0f && a.tilt == 0.0f) return false;
  if (!Finite(pos) || !Finite(look)) return false;
  V3 view = Sub(look, pos);
  const V3 ahead = Normalize({view.x, 0.0f, view.z}, {0.0f, 0.0f, 1.0f});
  const V3 right = Cross(ahead, {0.0f, 1.0f, 0.0f});
  V3 move = Add(Scale(ahead, a.forward), Scale(right, a.side));
  move.y += std::max(a.height, kCockpitLowestHeight);
  V3 axis;
  if (a.tilt != 0.0f && RaiseAxis(view, axis)) view = RotAxis(view, axis, a.tilt);
  pos = Add(pos, move);
  look = Add(pos, view);
  return true;
}

struct BoomLegacyGate {
  std::atomic<bool> applied{false};
  void BoomFrame() { applied.store(true, std::memory_order_relaxed); }
  bool MatrixMayApply() { return !applied.exchange(false, std::memory_order_relaxed); }
};

}  // namespace larecomp::camorbit
