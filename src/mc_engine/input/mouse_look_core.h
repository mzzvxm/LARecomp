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
//  LookState     the view angles the mouse has built up, and how they come back behind the car after a short idle (the game's own lookaround:
//                LookaroundDelayTime, then LookaroundDecayRate, camera_look.h).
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
  float return_delay = 0.35f;  // seconds without motion before the view starts easing back (the game's LookaroundDelayTime)
  float return_rate = 4.0f;    // 1 / seconds: the fraction of the remaining angle that comes back per second (LookaroundDecayRate)
  // On the driving boom the game's own lookaround returns the view (same lerp and limit as the pad), so StepLook holds the
  // target after the idle delay and the camera hook stops writing and lets the producer swing it back.
  bool game_returns = false;
  // The old finished-matrix look's limits. The driving boom path replaces these with the pad's
  // pan limits only while that path is active; cinematics, replays and the boom-off fallback keep
  // these defaults and the cam_freelook_yaw_limit / cam_freelook_pitch_limit cvars.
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

inline void ApplyPadLookLimits(LookParams& p, const PadLookLimits& l) {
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
// The camera's own pad limits: orbiting rigs 2-4 pan with LookaroundPanLeft/Right; rig 1 (cockpit) turns in place within
// LookaroundLimitLeft/Right; rig 0 (bumper) caps its head turn at 45 degrees.
constexpr float kBumperYawLimit = 0.785398163f;
inline PadLookLimits PadLookLimitsForRig(const PadLookTune& tune, int32_t rig) {
  if (rig == 0) {
    PadLookLimits out = tune.inplace_limits;
    out.yaw_limit_left = out.yaw_limit_right = kBumperYawLimit;
    return out;
  }
  return rig == 1 ? tune.inplace_limits : tune.limits;
}
inline float PadLookYaw(float yaw, const PadLookLimits& l) {
  return std::clamp(yaw, -l.yaw_limit_right, l.yaw_limit_left);
}
// The right stick's Y the game sees for mouse pitch: full deflection at the pad's own pitch limit and the same sign as
// the pad (mouse up is negative pitch and positive stick Y, which raises the pad camera). The game's lookaround then
// applies its own limits, boom-distance lift, speed scaling and return.
inline int16_t PadLookStickY(float pitch, const PadLookLimits& l, float full = 32767.0f) {
  const float limit = pitch < 0.0f ? l.pitch_limit_up : l.pitch_limit_down;
  if (!(limit > 0.0f)) return 0;
  const float n = std::clamp(-pitch / limit, -1.0f, 1.0f);
  return static_cast<int16_t>(std::lround(n * full));
}
// The inverse of the game's lookaround lift (cs+460, full stick 0.75 m): the mouse pitch a producer-returned lift stands for.
inline float PadLookPitchFromLift(float lift, const PadLookLimits& l, float lift_range = 0.75f) {
  if (!(lift_range > 0.0f)) return 0.0f;
  return lift >= 0.0f ? -lift / lift_range * l.pitch_limit_up : -lift / lift_range * l.pitch_limit_down;
}
struct LookState {
  float yaw = 0.0f;
  float pitch = 0.0f;
  float idle = 0.0f;  // seconds since the mouse last moved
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

// One camera tick. `engaged` = relative mode is on and the mouse is steering. dx / dy are the raw counts since the last tick, dt the seconds.
inline void StepLook(LookState& s, bool engaged, float dx, float dy, float dt, const LookParams& p) {
  const float ease = 1.0f - std::exp(-p.return_rate * dt);  // frame-rate independent
  if (!engaged) {
    // Whatever took the mouse away (an overlay, lost focus, a controller, the setting) should not leave the view parked to one side.
    s.yaw -= s.yaw * ease;
    s.pitch -= s.pitch * ease;
    s.idle = 0.0f;
    return;
  }
  if (p.invert_x) dx = -dx;
  if (p.invert_y) dy = -dy;
  const bool moving = (std::fabs(dx) + std::fabs(dy)) >= kMoveCounts;
  if (moving) {
    s.idle = 0.0f;
    // Displacement, not a rate: the counts are already per tick, scaling them by dt would make one movement mean different amounts at different frame rates.
    s.yaw += float(RadiansFor(dx, p.sens));
    s.pitch += float(RadiansFor(dy, p.sens));
  } else {
    s.idle += dt;
    if (s.idle >= p.return_delay && !p.game_returns) {
      s.yaw -= s.yaw * ease;
      s.pitch -= s.pitch * ease;
      // Below a twentieth of a degree there is nothing left to see, and an exponential never quite arrives on its own.
      if (std::fabs(s.yaw) < 0.001f) s.yaw = 0.0f;
      if (std::fabs(s.pitch) < 0.001f) s.pitch = 0.0f;
    }
  }
  if (p.yaw_limit_left >= kYawAllRound && p.yaw_limit_right >= kYawAllRound) {
    // All the way round: keep turning, past the back and on; the angle stays in [-pi, pi] so the return eases back the short way.
    s.yaw = float(std::remainder(double(s.yaw), 2.0 * kPiD));
  } else {
    s.yaw = std::clamp(s.yaw, -p.yaw_limit_right, p.yaw_limit_left);
  }
  s.pitch = std::clamp(s.pitch, -p.pitch_limit_up, p.pitch_limit_down);
}

inline bool LookReturnsThroughGame(const LookState& s, const LookParams& p) {
  return p.game_returns && s.idle >= p.return_delay;
}

// The boom draw: whether the producer owns the return, and what right-stick Y (if any) to merge into the pad state.
struct BoomLookWrite {
  bool released = false;
  int16_t stick_y = 0;
};
inline BoomLookWrite DecideBoomLookWrite(bool active, bool boom_path, const LookState& s, const LookParams& p,
                                          float pitch, const PadLookLimits& limits) {
  BoomLookWrite out;
  out.released = active && boom_path && LookReturnsThroughGame(s, p);
  if (active && boom_path && !out.released) out.stick_y = PadLookStickY(pitch, limits);
  return out;
}

// A stale right-stick Y is dangerous: the camera may have stopped ticking while a menu or map is up, and the pad poll would keep
// injecting the last look. TickCameraLook clears it when the gate/map/boom/active conditions fail; the keyboard layer also
// refuses a value stamped older than this.
constexpr int64_t kRoadLookStickMaxAgeMs = 100;
inline bool RoadLookStickAllowed(bool engaged, bool map_wants_pointer, bool boom_recent, bool look_active) {
  return engaged && !map_wants_pointer && boom_recent && look_active;
}
inline int16_t LiveRoadLookStickY(int16_t y, int64_t stamp_ms, int64_t now_ms) {
  if (!y || stamp_ms <= 0 || now_ms < stamp_ms || now_ms - stamp_ms > kRoadLookStickMaxAgeMs) return 0;
  return y;
}

// One camBoomCS's lookaround fields, as seen on successive hook calls. Only the boom whose fields the game producer moves is
// ours to write/read; a second boom can stay frozen at our pre-lerp write unless it is zeroed explicitly.
struct BoomLookTrack {
  bool have = false;
  float last_yaw = 0.0f;
  float last_lift = 0.0f;
  float wrote_yaw = 0.0f;  // raw cs+452 value we wrote (before the producer's lerp)
};
inline bool BoomLookObserve(BoomLookTrack& t, float yaw, float lift) {
  const bool moved = t.have && std::isfinite(yaw) && std::isfinite(lift) &&
                     (std::fabs(yaw - t.last_yaw) > 1e-4f || std::fabs(lift - t.last_lift) > 1e-4f);
  if (std::isfinite(yaw)) t.last_yaw = yaw;
  if (std::isfinite(lift)) t.last_lift = lift;
  t.have = true;
  return moved;
}
inline bool BoomLookHoldsWrite(const BoomLookTrack& t, float yaw) {
  return t.wrote_yaw != 0.0f && std::isfinite(yaw) &&
         std::fabs(yaw - t.wrote_yaw) <= 1e-4f * std::max(1.0f, std::fabs(t.wrote_yaw));
}
inline void BoomLookNoteWrite(BoomLookTrack& t, float raw_yaw) {
  t.wrote_yaw = raw_yaw;
  t.last_yaw = raw_yaw;
}
inline void BoomLookNoteCleared(BoomLookTrack& t) {
  t.wrote_yaw = 0.0f;
  t.last_yaw = 0.0f;
}

constexpr int kBoomLookSlots = 8;
struct BoomLookEntry {
  uint32_t id = 0;
  BoomLookTrack track;
  int64_t last_seen = 0;
  int64_t last_moved = 0;
};

// The camBoomCS objects in play. The boom whose lookaround fields moved most recently is live; a camera-view change moves a
// new boom, which hands the live role over. The table keeps the eight most recently seen booms and evicts the least recently
// seen non-live one when a new address arrives.
struct BoomLookTable {
  BoomLookEntry entries[kBoomLookSlots] = {};
  uint32_t live_id = 0;

  BoomLookEntry* Find(uint32_t id) {
    if (!id) return nullptr;
    for (auto& e : entries) if (e.id == id) return &e;
    return nullptr;
  }
  const BoomLookEntry* Find(uint32_t id) const {
    if (!id) return nullptr;
    for (const auto& e : entries) if (e.id == id) return &e;
    return nullptr;
  }

  BoomLookEntry* FindOrInsert(uint32_t id, int64_t now, uint32_t* evicted_id = nullptr,
                              BoomLookTrack* evicted = nullptr) {
    if (!id) return nullptr;
    if (auto* e = Find(id)) {
      e->last_seen = now;
      return e;
    }
    BoomLookEntry* pick = nullptr;
    for (auto& e : entries) if (!e.id) { pick = &e; break; }
    if (!pick) {
      for (auto& e : entries) {
        if (e.id == live_id) continue;
        if (!pick || e.last_seen < pick->last_seen) pick = &e;
      }
      if (!pick) for (auto& e : entries) if (!pick || e.last_seen < pick->last_seen) pick = &e;
    }
    if (!pick) return nullptr;
    if (pick->id) {
      if (evicted_id) *evicted_id = pick->id;
      if (evicted) *evicted = pick->track;
      if (pick->id == live_id) live_id = 0;
    }
    *pick = BoomLookEntry{};
    pick->id = id;
    pick->last_seen = now;
    return pick;
  }

  bool Observe(uint32_t id, float yaw, float lift, int64_t now, uint32_t* evicted_id = nullptr,
               BoomLookTrack* evicted = nullptr) {
    BoomLookEntry* e = FindOrInsert(id, now, evicted_id, evicted);
    if (!e) return false;
    const bool moved = BoomLookObserve(e->track, yaw, lift);
    if (moved) {
      e->last_moved = now;
      live_id = id;
    }
    return moved;
  }

  void ResetLive() { live_id = 0; }
  // A live boom that stops being hooked (car change, respawn at a new address) must not block the next one.
  bool ExpireLive(int64_t now, int64_t max_age_ns = 250'000'000) {
    if (!live_id) return false;
    const BoomLookEntry* e = Find(live_id);
    if (e && now - e->last_seen <= max_age_ns) return false;
    live_id = 0;
    return true;
  }
  bool IsLive(uint32_t id) const { return live_id != 0 && live_id == id; }
  bool ShouldDrive(uint32_t id) const { return live_id == 0 || live_id == id; }
  int Size() const {
    int n = 0;
    for (const auto& e : entries) if (e.id) ++n;
    return n;
  }
};

enum class BoomLookReleaseAction { Leave, Zero };
inline BoomLookReleaseAction DecideBoomLookRelease(bool live, bool holds_write) {
  return (!live && holds_write) ? BoomLookReleaseAction::Zero : BoomLookReleaseAction::Leave;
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
// Keyboard steering
// ---------------------------------------------------------------------------------------------------------------------------------------
struct SteerParams {
  float rise_s = 0.20f;    // seconds from centre to full lock while a steering key is held
  float return_s = 0.25f;  // seconds from full lock back to centre when it is let go
};

// One step of the ramp: `value` (-1 full left .. +1 full right) moves towards `dir` at 1 / rise_s per second, towards the centre at 1 / return_s per second when the key
// is let go. Opposite steering starts from centre immediately; zero rise means full lock at once. A tap is a small correction, a held key sweeps to full lock.
// dt is clamped to 0.1 s so that a stall is not a jump.
inline float StepSteer(float value, int dir, float dt, const SteerParams& p) {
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
// steering target. While the keyboard owns steering, the game's approach uses
// the keyboard ramp's rate. This is a pad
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
  bool Enabled(bool ramp, bool menu, bool overlay) const { return ramp && !menu && Focused() && !overlay; }
  int16_t Axis(bool overlay) const {
    if (!Focused() || overlay || axis_epoch_.load(std::memory_order_acquire) != losses_.load(std::memory_order_acquire)) return 0;
    return axis_.load(std::memory_order_acquire);
  }
  float Value() const { return value_; }  // game thread only
  void Reset() { value_ = 0; axis_.store(0, std::memory_order_release); }
  KeyboardSteerStep Advance(int dir, float dt, const SteerParams& params, bool ramp, bool menu, bool overlay) {
    return AdvanceWith(dir, dt, params, ramp, menu, overlay, [] {});
  }
  template <typename BeforePublish>
  KeyboardSteerStep AdvanceWith(int dir, float dt, const SteerParams& params, bool ramp, bool menu, bool overlay, BeforePublish before_publish) {
    const uint64_t losses = losses_.load(std::memory_order_acquire);
    if (losses != seen_losses_) value_ = 0;
    seen_losses_ = losses;
    const auto step = StepKeyboardSteer(value_, dir, dt, params, Enabled(ramp, menu, overlay));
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
