#pragma once
// The pure parts of mouse look and keyboard steering: no SDK, no window, no guest memory, so
// larecomp_mouse_look_test (mouse_look_test.cpp) can run them without the game. The runtime half is mouse_look.cpp (relative mouse mode,
// the window listener, the gate's facts), camera_look.cpp (what the look does to the camera) and keyboard_native.cpp (the steering ramp's feed).
//
//  DeltaSum      the mouse's raw motion: the UI thread adds every motion event's dx / dy, the game thread takes the sum with exchange(0).
//                Fixed point (1/1024 of a count), so fractions add up and the two axes are plain atomics.
//  Gate          whether relative mouse mode should be on: only while the keyboard and mouse are the active device, the window has focus, a car
//                is on the road (no menu, overlay, map or phone) and mouse look is wanted. It lets go at once on every hard reason (a controller
//                took over, focus lost, a menu or overlay opened, the setting turned off) and waits a moment before it takes hold or lets go on
//                a soft one (a HUD that skipped a beat), so that the pointer does not flap.
//  LookState     the view angles the mouse has built up, and how they come back behind the car: they stay while the car is parked, and swing
//                back a moment after the mouse stops while it moves. The mouse never reaches the game as a stick on the road.
//  Steer ramp    full lock builds up while a steering key is held and returns to centre when it is let go. Rise time can also be set to zero.
//
// ---------------------------------------------------------------------------------------------------------------------------------------
// THE SENSITIVITY RULE (kLookRadiansPerCount, cam_freelook_sens)
//   The view turns `sens` radians for every RAW mouse count, the number the mouse itself reports (SDL's relative motion: unaccelerated, the
//   same on every Windows pointer-speed setting). The old look took the cursor's pixel movement, and at Windows' default pointer speed (6 of 11,
//   "enhance pointer precision" off) one count is one pixel; so the default stays 0.0035 rad per count (0.2 degrees) and the same movement of the
//   hand turns the view as far as before at default sensitivity, whatever the mouse's DPI is. The rows' values (0.0015 ... 0.01) keep their
//   meaning, so the launcher's list needs no change. What the default means on the desk, for a 360 degree turn (1795 counts):
//       400 DPI  11.4 cm      800 DPI  5.7 cm      1600 DPI  2.8 cm      3200 DPI  1.4 cm
//   and a quick glance to the side (90 degrees, 449 counts) is 1.4 cm at 800 DPI, 0.7 cm at 1600 DPI. A mouse with a different DPI is a
//   different feel by exactly its DPI ratio; the row is the answer (LOOK SENS: 0.0015 ... 0.01), not a guess at the hardware.
//   If Windows' pointer acceleration was on, the old look turned further for a fast flick than for a slow one; raw counts are the same for both.
// ---------------------------------------------------------------------------------------------------------------------------------------

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace larecomp::mouselook {

constexpr double kLookRadiansPerCount = 0.0035;

// Radians the view turns for `counts` raw counts at sensitivity `sens` (radians per count).
inline double RadiansFor(double counts, double sens) { return counts * sens; }

// Capture tests can feed a menu camera or the road look while its window is behind another window.
inline bool CaptureFocus(bool focused, bool test_focus, bool menu_camera) {
  return focused || (test_focus && menu_camera);
}

// The game's idle camera: when no throttle, brake or handbrake was touched for a while, the local control's idle
// timer reaches the game's threshold and the camera drifts to its idle shot. A real turn of the road camera with the
// mouse counts as player input for that timer, the way the right stick does. A mouse at rest can report a count or
// two of noise now and then, so a turn is at least kIdleWakeCounts on one axis; those little deltas do not count.
inline constexpr float kIdleWakeCounts = 3.0f;
inline constexpr int64_t kIdleWakeFreshNs = 150'000'000;
inline bool LookWakes(bool engaged, float dx, float dy) {
  if (!engaged || !std::isfinite(dx) || !std::isfinite(dy)) return false;
  return std::max(std::fabs(dx), std::fabs(dy)) >= kIdleWakeCounts;
}
// True while a wake noted at `wake_ns` still applies (the local control update may run before the camera tick in a frame).
inline bool LookWakeRecent(int64_t now_ns, int64_t wake_ns) {
  return wake_ns > 0 && now_ns >= wake_ns && now_ns - wake_ns <= kIdleWakeFreshNs;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The raw delta sum
// ---------------------------------------------------------------------------------------------------------------------------------------
class DeltaSum {
 public:
  static constexpr double kScale = 1024.0;

  // UI thread: one motion event's dx / dy (counts; fractional when the window's pixel density is not 1).
  void Add(float dx, float dy) {
    if (dx != 0.0f) x_.fetch_add(static_cast<int64_t>(std::llround(double(dx) * kScale)), std::memory_order_relaxed);
    if (dy != 0.0f) y_.fetch_add(static_cast<int64_t>(std::llround(double(dy) * kScale)), std::memory_order_relaxed);
  }
  // Game thread: everything added since the last Take.
  void Take(float& dx, float& dy) {
    dx = static_cast<float>(double(x_.exchange(0, std::memory_order_relaxed)) / kScale);
    dy = static_cast<float>(double(y_.exchange(0, std::memory_order_relaxed)) / kScale);
  }
  void Clear() {
    x_.store(0, std::memory_order_relaxed);
    y_.store(0, std::memory_order_relaxed);
  }

 private:
  std::atomic<int64_t> x_{0};
  std::atomic<int64_t> y_{0};
};

// ---------------------------------------------------------------------------------------------------------------------------------------
// The gate: should relative mouse mode be on?
// ---------------------------------------------------------------------------------------------------------------------------------------
struct Facts {
  bool wanted = false;          // mouse look is switched on (cam_freelook) and the camera is asking
  bool keyboard_mouse = false;  // the active device is the keyboard and mouse (input_state.h)
  bool focused = false;         // the game window has the focus
  bool driving = false;         // a car is on the road: the race HUD is updating and the game is not paused
  bool menu = false;            // a menu screen is up (the pause menu, the garage, a pop-up, the map's movie ...)
  bool phone = false;           // the Sidekick phone is up
  bool map = false;             // the full map has the pointer
  bool overlay = false;         // an overlay (F4, a browser) wants the mouse
  bool cutscene = false;        // a cutscene is playing (the script is on a scene, or the camera hand-over)
  bool drag = false;            // off the road (a menu, the garage, the pause menu, the photo mode) with a mouse button held: the mouse is the right stick
};

enum class Why : uint8_t { On = 0, Off, Overlay, NoFocus, PadInUse, Cutscene, Menu, Map, Phone, NotDriving, Drag };

// The first reason that says no (hard reasons first, NotDriving last: it is the soft one).
// A drag off the road needs no look to be wanted and no car: only the hard reasons (an overlay, the focus, a controller, the map, the phone) stop it.
inline Why Decide(const Facts& f) {
  if (f.drag && f.focused && f.keyboard_mouse && !f.overlay && !f.map && !f.phone && !f.cutscene) return Why::Drag;
  if (!f.wanted) return Why::Off;
  if (f.overlay) return Why::Overlay;
  if (!f.focused) return Why::NoFocus;
  if (!f.keyboard_mouse) return Why::PadInUse;
  if (f.cutscene) return Why::Cutscene;
  if (f.menu) return Why::Menu;
  if (f.map) return Why::Map;
  if (f.phone) return Why::Phone;
  if (!f.driving) return Why::NotDriving;
  return Why::On;
}

inline const char* WhyText(Why w) {
  switch (w) {
    case Why::On: return "the keyboard and mouse are in use and a car is on the road";
    case Why::Off: return "mouse look is off";
    case Why::Overlay: return "an overlay wants the mouse";
    case Why::NoFocus: return "the window lost the focus";
    case Why::PadInUse: return "a controller is in use";
    case Why::Cutscene: return "a cutscene is playing";
    case Why::Menu: return "a menu is up";
    case Why::Map: return "the map has the pointer";
    case Why::Phone: return "the Sidekick phone is up";
    case Why::NotDriving: return "no car is being driven";
    case Why::Drag: return "a mouse button is held off the road: the mouse drags the right stick";
  }
  return "?";
}

// The controller being the device in use is the one reason the mouse's look is off: with the keyboard and mouse it would be on.
inline bool OnlyTheDeviceIsAway(Facts f) {
  if (f.keyboard_mouse) return false;
  f.keyboard_mouse = true;
  f.drag = false;
  const Why why = Decide(f);
  return why == Why::On || why == Why::NotDriving;  // NotDriving is the soft reason, ridden out by the caller as the gate does
}

class Gate {
 public:
  // How long everything must say yes before relative mode is taken, and how long a soft "no" (NotDriving) is ridden out.
  static constexpr int64_t kEngageDelayMs = 150;
  static constexpr int64_t kSoftReleaseMs = 500;

  // Once per frame with the facts and a monotonic clock in milliseconds. Returns whether relative mode should be on.
  bool Step(const Facts& f, int64_t now_ms) {
    const bool was_drag = why_ == Why::Drag;
    why_ = Decide(f);
    if (why_ == Why::Drag) {
      // A drag starts with the button: no delay, or the first stretch of it would be lost.
      soft_since_ = -1;
      want_since_ = -1;
      on_ = true;
      return true;
    }
    if (why_ == Why::On) {
      soft_since_ = -1;
      if (!on_) {
        if (want_since_ < 0) want_since_ = now_ms;
        if (now_ms - want_since_ >= kEngageDelayMs) on_ = true;
      }
      return on_;
    }
    want_since_ = -1;
    // A released menu drag gives the pointer back immediately, even when the
    // car view has no menu movie. The road's soft-release grace is unchanged.
    if (why_ == Why::NotDriving && on_ && !was_drag) {
      if (soft_since_ < 0) soft_since_ = now_ms;
      if (now_ms - soft_since_ < kSoftReleaseMs) return true;
    }
    soft_since_ = -1;
    on_ = false;
    return false;
  }
  Why why() const { return why_; }
  bool on() const { return on_; }

 private:
  bool on_ = false;
  int64_t want_since_ = -1;  // since when everything has said yes
  int64_t soft_since_ = -1;  // since when only the soft reason has said no
  Why why_ = Why::Off;
};

// ---------------------------------------------------------------------------------------------------------------------------------------
// The look angles
// ---------------------------------------------------------------------------------------------------------------------------------------
constexpr double kPiD = 3.14159265358979323846;
constexpr float kYawAllRound = 3.14f;

struct LookParams {
  float sens = float(kLookRadiansPerCount);  // radians per raw count
  bool invert_x = false;
  bool invert_y = false;
  float return_delay = 1.5f;  // seconds the car moves with the mouse still before the view swings back
  float return_rate = 4.0f;   // the swing's speed: 4 is the calm one, higher is faster, 0 never returns
  bool parked = false;        // the car stands: the view stays where it was left
  bool keep = false;          // not engaged (a menu, the map, lost focus), yet a parked view stays; not for a controller or a cutscene
  // How far the view may turn; cam_freelook_yaw_limit / cam_freelook_pitch_limit only ever tighten these.
  float yaw_limit_left = float(kPiD);
  float yaw_limit_right = float(kPiD);
  float pitch_limit_up = 0.70f;
  float pitch_limit_down = 0.70f;
};

struct PadLookLimits {
  float yaw_limit_left = 1.25f;   // LookaroundPanLeft
  float yaw_limit_right = 1.25f;  // LookaroundPanRight
  float pitch_limit_up = 0.10f;   // LookaroundLimitUp
  float pitch_limit_down = 0.10f; // LookaroundLimitDown
};

inline bool ValidLookLimit(float v) { return std::isfinite(v) && v >= 0.05f && v <= float(kPiD); }
inline PadLookLimits ResolvePadLookLimits(bool has_pans, float pan_left, float pan_right, float limit_up, float limit_down) {
  PadLookLimits out;
  if (has_pans) {
    if (ValidLookLimit(pan_left)) out.yaw_limit_left = pan_left;
    if (ValidLookLimit(pan_right)) out.yaw_limit_right = pan_right;
  }
  if (ValidLookLimit(limit_up)) out.pitch_limit_up = limit_up; if (ValidLookLimit(limit_down)) out.pitch_limit_down = limit_down;
  return out;
}

inline void ApplyLookLimits(LookParams& p, const PadLookLimits& l) {
  p.yaw_limit_left = l.yaw_limit_left; p.yaw_limit_right = l.yaw_limit_right;
  p.pitch_limit_up = l.pitch_limit_up; p.pitch_limit_down = l.pitch_limit_down;
}

// A snapshot of one registered lookaround tune, for the newest-complete selection. The tune has no height field:
// the 0.75 m pad lift below was measured on the driving boom with ry held at rest.
struct PadTuneFields {
  bool complete = false;
  float pan_left = 0.0f, pan_right = 0.0f, limit_left = 0.0f, limit_right = 0.0f;
  float limit_up = 0.0f, limit_down = 0.0f, lerp = 0.2f;
};
struct PadLookTune {
  PadLookLimits limits;          // orbiting rigs: LookaroundPanLeft/Right
  PadLookLimits inplace_limits;  // mounted rigs: LookaroundLimitLeft/Right
  float lerp = 0.2f;
};
inline PadLookTune ResolveNewestPadTune(const PadTuneFields* tunes, int count) {
  for (int i = count - 1; i >= 0; --i) {
    if (!tunes[i].complete) continue;
    PadLookTune out;
    out.limits = ResolvePadLookLimits(true, tunes[i].pan_left, tunes[i].pan_right, tunes[i].limit_up,
                                      tunes[i].limit_down);
    out.inplace_limits = out.limits;
    if (ValidLookLimit(tunes[i].limit_left)) out.inplace_limits.yaw_limit_left = tunes[i].limit_left;
    if (ValidLookLimit(tunes[i].limit_right)) out.inplace_limits.yaw_limit_right = tunes[i].limit_right;
    if (std::isfinite(tunes[i].lerp) && tunes[i].lerp >= 0.0f && tunes[i].lerp < 0.95f) out.lerp = tunes[i].lerp;
    return out;
  }
  return {};
}
// The mouse's limits for a camera view. The chase cameras (rigs 2 to 4) turn all the way round; bumper (0) and cockpit (1) turn like a
// head, sideways as far as the controller does (the bumper 45 degrees each way).
constexpr float kBumperYawLimit = 0.785398163f;
constexpr float kChasePitchLimit = 0.70f;
constexpr float kMountedPitchLimit = 0.40f;
constexpr float kCockpitUpLimit = 0.20f;  // higher than this the cockpit shows little but the roof lining
inline PadLookLimits MouseLookLimitsForRig(const PadLookTune& tune, int32_t rig) {
  PadLookLimits out;
  if (rig == 0 || rig == 1) {
    out = tune.inplace_limits;
    if (rig == 0) out.yaw_limit_left = out.yaw_limit_right = kBumperYawLimit;
    out.pitch_limit_up = out.pitch_limit_down = kMountedPitchLimit;
    if (rig == 1) out.pitch_limit_up = kCockpitUpLimit;
  } else {
    out.yaw_limit_left = out.yaw_limit_right = float(kPiD);
    out.pitch_limit_up = out.pitch_limit_down = kChasePitchLimit;
  }
  return out;
}

// Whether one of the game's button actions is down, from the two bytes of its output the game itself compares (sub_822A4BB8).
inline bool ActionDown(uint8_t value, uint8_t rest) { return uint8_t(value ^ rest) > 127; }

// Whether the car stands, from its position: below 4 km/h it does, above 6 km/h it does not. The speed is measured over at least a tenth
// of a second, so it does not depend on the frame rate.
constexpr float kParkBelow = 4.0f / 3.6f;
constexpr float kMoveAbove = 6.0f / 3.6f;
struct CarMotion {
  bool have = false;
  bool parked = true;
  // A car that is somewhere else at once was put there (a race start, a respawn, another car): the view goes straight.
  static constexpr float kJumpSpeed = 150.0f;  // m/s
  static constexpr float kJumpAfterGap = 10.0f;  // m moved, beyond what the last speed explains, while nothing was sampled
  float speed = 0.0f;  // the last one measured, m/s
  double t = 0.0;
  float x = 0.0f, y = 0.0f, z = 0.0f;
  uint32_t from = 0;  // the camera the samples come from
  double seen = 0.0;
  // True when the car has jumped. `camera` names who reports: each camera view has its own idea of the car's frame (half a metre apart),
  // so one is followed, and another only once that one has been silent for a quarter of a second.
  bool Sample(double now, uint32_t camera, float px, float py, float pz) {
    if (!std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz)) return false;
    if (have && camera != from && now - seen < 0.25 && now >= seen) return false;
    const bool other = camera != from;
    from = camera;
    seen = now;
    if (!have || other || now < t || now - t > 0.5) {
      const float gx = px - x, gy = py - y, gz = pz - z;
      // A car still driving has gone on in the meantime: allow for that, with some to spare.
      const float may = kJumpAfterGap + 1.5f * speed * float(std::max(0.0, now - t));
      const bool jumped = have && std::sqrt(gx * gx + gy * gy + gz * gz) > may;
      have = true;
      if (jumped) parked = true, speed = 0.0f;
      t = now; x = px; y = py; z = pz;
      return jumped;
    }
    if (now - t < 0.1) return false;
    const float dx = px - x, dy = py - y, dz = pz - z;
    speed = float(std::sqrt(dx * dx + dy * dy + dz * dz) / (now - t));
    const bool jumped = speed > kJumpSpeed;
    if (speed < kParkBelow || jumped) parked = true;
    else if (speed > kMoveAbove) parked = false;
    if (jumped) speed = 0.0f;
    t = now; x = px; y = py; z = pz;
    return jumped;
  }
};

struct LookState {
  float yaw = 0.0f;
  float pitch = 0.0f;
  float idle = 0.0f;  // seconds the car has moved with the mouse still
  // The swing back: a path fixed when it starts, so it is the same at any frame rate.
  bool swinging = false;
  float swing_t = 0.0f, swing_time = 0.0f;  // where on the path, and its whole length, in seconds
  float swing_run = 1.0f;                   // 1 while the car moves; runs down to 0 when it stops, so the swing brakes
  float from_yaw = 0.0f, from_pitch = 0.0f;
};

// A yaw limit this close to pi means no limit at all: the view spins freely instead of stopping behind the car.

// Motion under this many counts in a frame is not "the player is looking around": a raw sensor does not jitter, so one count is real motion.
constexpr float kMoveCounts = 0.5f;

// The counts StepLook turns by, from the mouse's raw counts. The game turns its camera with RotateY (camera_look.cpp:
// x' = x cos + z sin, z' = -x sin + z cos), which swings the view to the LEFT for a positive yaw, while the mouse's dx grows to the
// right: a mouse moved right has to give a negative yaw. Up and down need no change: a positive pitch raises the camera's backward
// row, which tilts the view down, and the mouse's dy grows downwards.
inline float LookCountsX(float mouse_dx) { return -mouse_dx; }
inline float LookCountsY(float mouse_dy) { return mouse_dy; }

// The swing back behind the car. A swing from angle A takes 0.65 + 0.35 A seconds at the calm speed (45 degrees 0.9 s, from the front 1.75 s),
// never turning faster than kSwingMaxSpeed there. It starts and ends at rest.
constexpr float kSwingBaseSeconds = 0.65f;
constexpr float kSwingSecondsPerRadian = 0.35f;
constexpr float kSwingMaxSpeed = 2.8f;   // radians per second at the calm speed
constexpr float kSwingCalmRate = 4.0f;   // RECENTER SPEED's default step
constexpr float kSwingBrakeSeconds = 0.4f;  // how long a swing takes to stop when the car stops
inline float SwingSeconds(float angle, float rate) {
  const float a = std::fabs(angle);
  const float calm = std::max(kSwingBaseSeconds + kSwingSecondsPerRadian * a, 1.5f * a / kSwingMaxSpeed);
  return calm / std::sqrt(std::max(rate, 0.01f) / kSwingCalmRate);
}

// One camera tick. `engaged` = relative mode is on and the mouse is steering. dx / dy are the raw counts since the last tick, dt the seconds.
inline void StepLook(LookState& s, bool engaged, float dx, float dy, float dt, const LookParams& p) {
  if (p.invert_x) dx = -dx;
  if (p.invert_y) dy = -dy;
  const bool moving = engaged && (std::fabs(dx) + std::fabs(dy)) >= kMoveCounts;
  if (s.yaw == 0.0f && s.pitch == 0.0f) s.swinging = false;  // the view was put straight from outside
  if (moving) {
    s.idle = 0.0f;
    s.swinging = false;
    // Displacement, not a rate: the counts are already per tick, scaling them by dt would make one movement mean different amounts at different frame rates.
    s.yaw += float(RadiansFor(dx, p.sens));
    s.pitch += float(RadiansFor(dy, p.sens));
  } else {
    // Whatever takes the view from the mouse (a controller, the setting, a cutscene, or a menu while driving) starts the swing at once; the
    // mouse itself waits for the car to move and then for the delay. While parked, a menu, the map or lost focus change nothing.
    const bool stands = p.parked && (engaged || p.keep);
    const bool start_now = !engaged && !stands;
    float before = s.idle;
    if (!engaged) s.idle = 0.0f;
    else if (!stands) s.idle += dt;
    if (!s.swinging && (s.yaw != 0.0f || s.pitch != 0.0f) && p.return_rate > 0.0f && !stands && (start_now || s.idle >= p.return_delay)) {
      s.swinging = true;
      s.swing_t = 0.0f;
      s.swing_run = 1.0f;
      s.from_yaw = s.yaw;
      s.from_pitch = s.pitch;
      s.swing_time = SwingSeconds(std::max(std::fabs(s.yaw), std::fabs(s.pitch)), p.return_rate);
      // Only the part of this tick past the delay has run.
      before = start_now ? 0.0f : std::max(0.0f, s.idle - std::max(before, p.return_delay));
      dt = start_now ? dt : before;
    }
    if (s.swinging) {
      // The swing's own clock: `run` moves linearly to 0 or 1, and the clock advances by the area under it.
      const float target = stands ? 0.0f : 1.0f;
      const float to_target = std::fabs(target - s.swing_run) * kSwingBrakeSeconds;
      const float ramp = std::min(dt, to_target);
      const float end = s.swing_run + (target > s.swing_run ? ramp : -ramp) / kSwingBrakeSeconds;
      s.swing_t += 0.5f * (s.swing_run + end) * ramp + target * (dt - ramp);
      s.swing_run = ramp < dt ? target : end;
      const float u = s.swing_time > 0.0f ? std::min(s.swing_t / s.swing_time, 1.0f) : 1.0f;
      const float left = 1.0f - u * u * (3.0f - 2.0f * u);
      s.yaw = s.from_yaw * left;
      s.pitch = s.from_pitch * left;
      if (u >= 1.0f || (stands && s.swing_run <= 0.0f)) {
        s.swinging = false;
        s.idle = 0.0f;
      }
    }
    if (stands && !s.swinging) s.idle = 0.0f;
  }
  if (p.yaw_limit_left >= kYawAllRound && p.yaw_limit_right >= kYawAllRound) {
    // All the way round: keep turning, past the back and on; the angle stays in [-pi, pi] so the return eases back the short way.
    s.yaw = float(std::remainder(double(s.yaw), 2.0 * kPiD));
  } else {
    s.yaw = std::clamp(s.yaw, -p.yaw_limit_right, p.yaw_limit_left);
  }
  s.pitch = std::clamp(s.pitch, -p.pitch_limit_up, p.pitch_limit_down);
}

// Look Back after the mouse turned the view. A controller's Look Back makes the controller the device in use, which by itself would swing
// the mouse's angle away behind the game's look back. So a press right after the mouse had the view keeps it: it does not move while the
// button is held, and afterwards it is treated as the mouse left it (it stays while parked, and comes back behind a moving car after the
// delay). It ends when the mouse is used again, the pad's right stick moves (the stick takes the view), the angle is back to zero, or
// anything besides the device takes the view (mouse look off, a cutscene, a menu, the map, the phone, an overlay, the focus). The
// controller's own Look Back is the right stick pulled down, so the stick counts as moving only once it has been out for longer than its
// way down takes, and not while it springs back after a release. Until it counts, the view does not start to swing.
struct LookBackKeep {
  float away = 1000.0f;      // seconds since the mouse's look was on
  float released = 1000.0f;  // seconds since Look Back was let go
  float stick = 0.0f;        // seconds the right stick has been out without a break
  bool kept = false;
  float yaw = 0.0f, pitch = 0.0f;  // where the view was on the last tick of the mouse's look
};
constexpr float kLookBackJustUsedS = 0.25f;  // the stick travels, and the device changes, before Look Back is read
constexpr float kLookBackSpringS = 0.2f;     // the stick is back at rest this long after Look Back is let go
enum class LookBackStep { kNormal, kFrozen, kAsMouse };
inline LookBackStep StepLookBackKeep(LookBackKeep& s, bool held, bool engaged, bool device_alone, bool has_angle, bool pad_stick,
                                     float dt) {
  s.away = engaged ? 0.0f : std::min(s.away + dt, 1000.0f);
  s.released = held ? 0.0f : std::min(s.released + dt, 1000.0f);
  s.stick = pad_stick ? std::min(s.stick + dt, 1000.0f) : 0.0f;
  if (!engaged && !device_alone) s.kept = false;
  if (held) {
    if (has_angle && s.away <= kLookBackJustUsedS && (engaged || device_alone)) s.kept = true;
    return s.kept && !engaged ? LookBackStep::kFrozen : LookBackStep::kNormal;
  }
  if (engaged || (s.stick > kLookBackJustUsedS && s.released > kLookBackSpringS) || !has_angle) s.kept = false;
  if (!s.kept) return LookBackStep::kNormal;
  return pad_stick ? LookBackStep::kFrozen : LookBackStep::kAsMouse;
}

// The camera tick's step of the look angles, with Look Back.
inline void StepLookWithLookBack(LookState& s, LookBackKeep& keep, bool look_back_held, bool engaged, bool device_alone, bool pad_stick,
                                 float dx, float dy, float dt, const LookParams& p) {
  const bool was_kept = keep.kept;
  const LookBackStep step =
      StepLookBackKeep(keep, look_back_held, engaged, device_alone, s.yaw != 0.0f || s.pitch != 0.0f, pad_stick, dt);
  if (step == LookBackStep::kFrozen) {
    if (!was_kept) s.yaw = keep.yaw, s.pitch = keep.pitch;  // undo what the swing moved before Look Back was read
    s.swinging = false;
    s.idle = 0.0f;  // the delay is counted from the release
    return;
  }
  StepLook(s, engaged || step == LookBackStep::kAsMouse, dx, dy, dt, p);
  if (engaged) keep.yaw = s.yaw, keep.pitch = s.pitch;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The mouse as the right stick, off the road
// ---------------------------------------------------------------------------------------------------------------------------------------
// The garage's turntable camera, the pause menu's way into the photo mode (the right stick pushed sideways: PHOTO_CAM_MOVE_LT / _RT) and the
// photo mode's own camera all read the RIGHT STICK, which a keyboard player does not have. While a mouse button is held there, the mouse's
// speed becomes a stick deflection: still = centred, `full_counts_s` raw counts per second = full lock, and anything that moves starts at
// `start` so that it clears the game's own dead zones. The garage's camera (sub_82251FD0) is the strictest reader measured: a 0.3 dead zone
// rescaled to 0..1 (sub_8260C5C8), and then anything at or under 0.1 of that counts as still -- so a stick under about 0.37 does nothing at
// all there. `start` = 0.55 lands a crawl at about 0.36 after that rescale.
// The mouse's events do not arrive in every frame (a 125 Hz mouse against a 144 Hz screen), so a frame without motion keeps the last target
// for `hold_s` before it counts as still; the value eases towards the target with time constant `smooth_s`.
struct DragParams {
  float full_counts_s = 900.0f;  // raw counts per second for full lock (about 3 cm/s at 800 DPI)
  float start = 0.55f;           // the deflection of the slightest motion
  float smooth_s = 0.04f;        // easing time constant
  float hold_s = 0.06f;          // a gap between mouse events this short is not a stop
  bool invert_x = false;
  bool invert_y = false;
};

struct DragStick {
  float x = 0.0f;   // -1 .. 1, positive is right
  float y = 0.0f;   // -1 .. 1, positive is UP (the pad's convention; the mouse's dy grows downwards)
  float tx = 0.0f;  // the last target, held across a short gap between events
  float ty = 0.0f;
  float idle = 0.0f;  // seconds since the last motion
};

inline float DragTarget(float counts, float dt, const DragParams& p) {
  if (!(dt > 0.0f) || counts == 0.0f) return 0.0f;
  const float speed = std::fabs(counts) / dt;
  const float m = std::min(1.0f, p.start + (1.0f - p.start) * speed / std::max(p.full_counts_s, 1.0f));
  return counts > 0.0f ? m : -m;
}

// One frame. `held` = the drag is on (a button is down, relative mode is on); off, the stick is centred at once, so a released button never
// leaves the camera turning.
inline void StepDrag(DragStick& s, bool held, float dx, float dy, float dt, const DragParams& p) {
  if (!held) {
    s = DragStick{};
    return;
  }
  dt = std::clamp(dt, 0.0f, 0.1f);
  if (p.invert_x) dx = -dx;
  if (p.invert_y) dy = -dy;
  if (dx != 0.0f || dy != 0.0f) {
    s.idle = 0.0f;
    s.tx = DragTarget(dx, dt, p);
    s.ty = DragTarget(-dy, dt, p);
  } else {
    s.idle += dt;
    if (s.idle > p.hold_s) {
      // A stop is a stop: centred at once, so the camera does not drift on after the hand has.
      s = DragStick{};
      s.idle = p.hold_s;
      return;
    }
  }
  const float a = p.smooth_s > 0.0f ? 1.0f - std::exp(-dt / p.smooth_s) : 1.0f;
  s.x += (s.tx - s.x) * a;
  s.y += (s.ty - s.y) * a;
  if (std::fabs(s.x) < 0.02f) s.x = 0.0f;
  if (std::fabs(s.y) < 0.02f) s.y = 0.0f;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// The drag where the view turns by as far as the mouse moved (photo mode, the garage's car view)
// ---------------------------------------------------------------------------------------------------------------------------------------
// Those cameras' angles are written directly, `sens` radians a count, so the stick above is not used for them: it turns speed into a
// deflection, jumps at the slightest motion and has a top speed. A mouse's events do not arrive evenly against the frames (125 Hz against 144),
// so a frame applies a share of what has arrived and the rest follows within a few hundredths of a second. Nothing is added or lost.
struct DragTurn {
  float x = 0.0f;  // counts that have arrived and are not applied yet
  float y = 0.0f;
};
constexpr float kDragTurnSmoothS = 0.02f;

inline void StepDragTurn(DragTurn& s, float dx, float dy, float dt, float& out_x, float& out_y) {
  s.x += dx;
  s.y += dy;
  const float a = dt > 0.0f ? 1.0f - std::exp(-std::min(dt, 0.1f) / kDragTurnSmoothS) : 0.0f;
  out_x = s.x * a;
  out_y = s.y * a;
  if (std::fabs(s.x - out_x) < 0.5f) out_x = s.x;  // under half a count left: all of it, so the view comes to rest
  if (std::fabs(s.y - out_y) < 0.5f) out_y = s.y;
  s.x -= out_x;
  s.y -= out_y;
}

// Photo mode's camera reads each stick axis as a number, takes the dead zone off, (|v| - zone) / (1 - zone), and turns by that times its own
// rate times the frame's time, then applies its limits. This is the number to hand it so that it turns by `turn` radians in this frame. It is
// not held to 1, so there is no top speed. 0 for no turn, or when there is no rate or time to turn with.
constexpr float kPhotoStickDeadZone = 0.3f;
inline float PhotoStickValue(float turn, float rate, float dt, float zone = kPhotoStickDeadZone) {
  if (turn == 0.0f || !(rate > 0.0f) || !(dt > 0.0f)) return 0.0f;
  const float v = zone + (1.0f - zone) * std::fabs(turn) / (rate * dt);
  return turn > 0.0f ? v : -v;
}

// What the camera touches it finds only after a step, where the step ends, and it takes back a step that ends inside something. A step far
// bigger than a stick's ends beyond what it should have touched (a quick drag down came to rest under the ground), so a frame's turn is taken in
// steps no bigger than the stick's own at 60 frames a second, all within that frame. Nothing is left over for later frames.
constexpr float kPhotoStepYaw = 2.0f / 60.0f;     // radians
constexpr float kPhotoStepPitch = 1.25f / 60.0f;  // radians
constexpr int kPhotoMaxSteps = 128;               // more than the whole range up and down; a turn beyond it in one frame is cut there
struct PhotoSteps {
  int count = 1;
  float yaw = 0.0f;  // radians in each step
  float pitch = 0.0f;
};
inline PhotoSteps SplitPhotoTurn(float yaw, float pitch) {
  const float need = std::max(std::fabs(yaw) / kPhotoStepYaw, std::fabs(pitch) / kPhotoStepPitch);
  PhotoSteps s;
  if (need > 1.0f) s.count = need < float(kPhotoMaxSteps) ? int(std::ceil(need)) : kPhotoMaxSteps;
  const float share = need > float(kPhotoMaxSteps) ? float(kPhotoMaxSteps) / need : 1.0f;
  s.yaw = yaw * share / float(s.count);
  s.pitch = pitch * share / float(s.count);
  return s;
}

// The garage's part preview camera keeps its two angles in its own unit and wraps the one across between `low` and `high`, a whole turn.
// This is what a turn of `turn` radians is in that unit; 0 when the two are not a range.
inline float OrbitTurnUnits(float turn, float low, float high) {
  const float range = high - low;
  return range > 0.0f && range < 10000.0f ? turn * range / 6.28318531f : 0.0f;
}

// How much slower a zoomed picture turns: in the proportion the picture is magnified. Fields of view in degrees; `unzoomed` is the camera's
// own before any zoom. 1 when either is not a field of view.
inline float DragZoomScale(float fov, float unzoomed) {
  if (!(fov > 1.0f && fov < 170.0f && unzoomed > 1.0f && unzoomed < 170.0f)) return 1.0f;
  constexpr float kHalfDegree = 3.14159265f / 360.0f;
  return std::tan(fov * kHalfDegree) / std::tan(unzoomed * kHalfDegree);
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Keyboard steering
// ---------------------------------------------------------------------------------------------------------------------------------------
struct SteerParams {
  // The keys ask for full lock at once and for centre at once, and the game's own steering turns the wheels at its own speed, as it
  // does for a stick pushed all the way. The two times below are then not read; they belong to quick steering.
  bool game_speed = false;
  float rise_s = 0.20f;    // seconds from centre to full lock while a steering key is held
  float return_s = 0.25f;  // seconds from full lock back to centre when it is let go
};

// What the keys ask for. At the game's speed (p.game_speed) that is `dir` itself. In quick steering it is one step of a ramp: `value` (-1 full left .. +1 full right) moves towards `dir` at 1 / rise_s per second, towards the centre at 1 / return_s per second when the key
// is let go. Opposite steering starts from centre immediately; zero rise means full lock at once. A tap is a small correction, a held key sweeps to full lock.
// dt is clamped to 0.1 s so that a stall is not a jump.
inline float StepSteer(float value, int dir, float dt, const SteerParams& p) {
  if (p.game_speed) return float(dir);
  dt = std::clamp(dt, 0.0f, 0.1f);
  const float back = 1.0f / std::max(p.return_s, 0.01f);
  if (dir == 0) {
    const float step = back * dt;
    return value > 0.0f ? std::max(value - step, 0.0f) : std::min(value + step, 0.0f);
  }
  const float d = float(dir);
  if (p.rise_s <= 0.0f) return d;
  if (value * d < 0.0f) value = 0.0f;
  const float rise = 1.0f / std::max(p.rise_s, 0.000001f);
  const float next = value + d * rise * dt;
  return std::clamp(next, -1.0f, 1.0f);
}

// A stick axis as the game's pad state holds it (-32767 .. 32767; positive is right).
inline int16_t SteerToAxis(float v) {
  const long a = std::lround(double(std::clamp(v, -1.0f, 1.0f)) * 32767.0);
  return static_cast<int16_t>(a);
}

// The measured pad response to the stick is ((|stick| - 0.19) / 0.81)^3
// above the edge, over 146 samples from one car. Invert that curve for the game's
// steering target. In quick steering the game's approach also takes the keyboard's
// own rate while the keys own the steering. This is a pad
// path fit: a wheel reports a different subtype and uses Steering_Wheel's map
// (wheel_fake.cpp), with separate 0.05 compensation (wheel_input.cpp).
inline int16_t KeyboardSteerToAxis(float v) {
  if (v == 0.0f) return 0;
  constexpr float kSteeringDeadZone = 0.19f;
  const float ramp = std::min(std::fabs(v), 1.0f);
  return SteerToAxis(std::copysign(kSteeringDeadZone + (1.0f - kSteeringDeadZone) * std::cbrt(ramp), v));
}

struct KeyboardSteerStep { float value; int16_t axis; };
inline KeyboardSteerStep StepKeyboardSteer(float value, int dir, float dt, const SteerParams& p, bool enabled) {
  if (!enabled) return {0.0f, 0};
  const float next = StepSteer(value, dir, dt, p);
  return {next, KeyboardSteerToAxis(next)};
}

template <typename Browser, typename Ui>
inline bool KeyboardOverlayCapturesInput(Browser browser, Ui ui) { return browser() || ui(); }

// Focus events arrive on the window thread; ramp steps arrive on the game thread.
// An epoch prevents an in-flight poll from restoring steering after focus loss.
class SteerGate {
public:
  void Focus(bool focused) {
    focused_.store(focused, std::memory_order_release);
    if (!focused) {
      axis_.store(0, std::memory_order_release);
      losses_.fetch_add(1, std::memory_order_acq_rel);
    }
  }
  bool Focused() const { return focused_.load(std::memory_order_acquire); }
  bool Enabled(bool menu, bool overlay) const { return !menu && Focused() && !overlay; }
  int16_t Axis(bool overlay) const {
    if (!Focused() || overlay || axis_epoch_.load(std::memory_order_acquire) != losses_.load(std::memory_order_acquire)) return 0;
    return axis_.load(std::memory_order_acquire);
  }
  float Value() const { return value_; }  // game thread only
  void Reset() { value_ = 0; axis_.store(0, std::memory_order_release); }
  KeyboardSteerStep Advance(int dir, float dt, const SteerParams& params, bool menu, bool overlay) {
    return AdvanceWith(dir, dt, params, menu, overlay, [] {});
  }
  template <typename BeforePublish>
  KeyboardSteerStep AdvanceWith(int dir, float dt, const SteerParams& params, bool menu, bool overlay, BeforePublish before_publish) {
    const uint64_t losses = losses_.load(std::memory_order_acquire);
    if (losses != seen_losses_) value_ = 0;
    seen_losses_ = losses;
    const auto step = StepKeyboardSteer(value_, dir, dt, params, Enabled(menu, overlay));
    value_ = step.value;
    before_publish();
    axis_.store(step.axis, std::memory_order_release);
    axis_epoch_.store(losses, std::memory_order_release);
    return step;
  }
private:
  std::atomic<bool> focused_{true};
  std::atomic<int16_t> axis_{0};
  std::atomic<uint64_t> losses_{0}, axis_epoch_{0};
  uint64_t seen_losses_ = 0;
  float value_ = 0;
};

// The key steering and the pad's stick on the same axis: the larger magnitude wins (the game's own rule for two sources of one output).
inline int16_t MergeAxis(int16_t stick, int16_t key) {
  const int s = stick < 0 ? -int(stick) : int(stick);
  const int k = key < 0 ? -int(key) : int(key);
  return k > s ? key : stick;
}

}  // namespace larecomp::mouselook
