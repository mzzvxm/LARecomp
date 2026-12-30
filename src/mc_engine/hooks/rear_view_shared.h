#pragma once
// ===========================================================================
// The rear view mirror's guest half of the SHARED VIEW: the rules
// ===========================================================================
// rear_view.cpp holds the hooks; what each one decides is here, as pure functions and small state machines on plain numbers, so a test needs no game (rear_view_shared_test.cpp).
// The host half (the view, the stamp, the glass overlay) talks to this one through gpu/mirror_view_link.h, the one link header; every rule here returns what the game did before when the switch
// (mcla_gpu_mirror_view, the same one that drives the host) is off.
//
//   1. THREE STATES of the mirror's phase: the HUD mirror shown (the game's way), the phase run for the side mirrors with the HUD form hidden, and off.
//   2. THE MARKERS that bracket the game's mirror phase for the host: one BEGIN and one END per phase, never nested, never an END without a BEGIN, a lost END closed at the next frame.
//   3. THE CAMERA: the mirror camera's field of view and aspect from the host's request (sub_8217D460's f1 is the VERTICAL field in DEGREES, f2 the aspect w/h).
//   4. THE CADENCE: the view's every-Nth-frame rate is the larger of the debug setting's and the host's.
//   5. THE PLACES of the HUD mirror on the screen (rearview_position).
// ===========================================================================

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "gpu/mirror_view_link.h"
#include "rear_view_cheap.h"

namespace larecomp::rearview_shared {

namespace vlink = mcla::gpu::mirror_view;  // the link header's namespace; not `link`: unistd.h declares a function of that name

// --- the HUD mirror's places ------------------------------------------------------------------------------------------------------------------------
// All in the game's 1280x720 picture. The frame mesh's window has its top left at (kWindowX, kWindowY) before any shift; the mirror's picture is the rectangle kWindowDx to the right of it,
// kWindowW wide (the defaults of rearview_window_dx and rearview_window_w). A position is a shift of both from there.
inline constexpr int kScreenW = 1280;
inline constexpr int kWindowX = 894;
inline constexpr int kWindowY = 60;
inline constexpr int kWindowDx = 22;
inline constexpr int kWindowW = 229;

// The centre of the picture after a shift.
constexpr double PictureCentreX(int shift_x) { return double(kWindowX + kWindowDx + shift_x) + double(kWindowW) / 2.0; }
// The shift that puts the picture in the middle of the screen, to the whole pixel on the left (the width is odd). The picture, not the frame ring: the ring reaches further to the right of its
// window than to the left, and without rearview_frame only the picture is seen. The picture is stamped into the scene at these coordinates on every aspect ratio, so the middle stays the middle.
inline constexpr int kCentreShiftX = (kScreenW - kWindowW) / 2 - (kWindowX + kWindowDx);

struct RearViewPreset {
  const char* name;
  int x;
  int y;
};
// "stock" is 60 px under the race position digits, which sit where the frame used to.
inline constexpr RearViewPreset kPresets[] = {
    {"stock", 0, 60},
    {"left_top", -852, 78},
    {"middle_top", kCentreShiftX, 2},
    {"left_down", -857, 298},
    {"middle_footer", kCentreShiftX, 565},
    {"right_down", 24, 349},
};

// Keep identities of cars whose main-view prep reached the lamp update this
// guest frame, so mirror prep skips only a real duplicate, not a stale
// visibility result. Cars beyond this bounded set get a mirror update rather
// than risking that their only update is skipped.
inline constexpr size_t kMainViewLampUpdateCapacity = 512;
static_assert((kMainViewLampUpdateCapacity & (kMainViewLampUpdateCapacity - 1)) == 0);

enum class LampUpdateView { kMain, kMirror };

struct LampUpdateCounts {
  uint32_t car = 0;
  uint16_t main = 0;
  uint16_t mirror = 0;
};

class LampUpdateCounter {
 public:
  void Reset() { cars_.fill(LampUpdateCounts{}); }

  void Record(uint32_t car, LampUpdateView view) {
    if (!car) return;
    const size_t start = (car >> 4) & (kMainViewLampUpdateCapacity - 1);
    for (size_t offset = 0; offset < cars_.size(); ++offset) {
      LampUpdateCounts& slot = cars_[(start + offset) & (kMainViewLampUpdateCapacity - 1)];
      if (slot.car == car || slot.car == 0) {
        slot.car = car;
        uint16_t& count = view == LampUpdateView::kMirror ? slot.mirror : slot.main;
        if (count < 0xffff) ++count;
        return;
      }
    }
  }

  LampUpdateCounts For(uint32_t car) const {
    if (!car) return {};
    const size_t start = (car >> 4) & (kMainViewLampUpdateCapacity - 1);
    for (size_t offset = 0; offset < cars_.size(); ++offset) {
      const LampUpdateCounts& slot = cars_[(start + offset) & (kMainViewLampUpdateCapacity - 1)];
      if (slot.car == car) return slot;
      if (slot.car == 0) return {};
    }
    return {};
  }

 private:
  std::array<LampUpdateCounts, kMainViewLampUpdateCapacity> cars_{};
};

class MainViewLampUpdateSet {
 public:
  void Reset() { cars_.fill(0); }

  void Record(uint32_t car) {
    if (!car) return;
    const size_t start = (car >> 4) & (kMainViewLampUpdateCapacity - 1);
    for (size_t offset = 0; offset < cars_.size(); ++offset) {
      uint32_t& slot = cars_[(start + offset) & (kMainViewLampUpdateCapacity - 1)];
      if (slot == car) return;
      if (slot == 0) {
        slot = car;
        return;
      }
    }
  }

  bool Contains(uint32_t car) const {
    if (!car) return false;
    const size_t start = (car >> 4) & (kMainViewLampUpdateCapacity - 1);
    for (size_t offset = 0; offset < cars_.size(); ++offset) {
      const uint32_t slot = cars_[(start + offset) & (kMainViewLampUpdateCapacity - 1)];
      if (slot == car) return true;
      if (slot == 0) return false;
    }
    return false;
  }

 private:
  std::array<uint32_t, kMainViewLampUpdateCapacity> cars_{};
};

inline thread_local MainViewLampUpdateSet g_main_view_lamp_updates;
inline thread_local LampUpdateCounter g_lamp_update_counter;
inline thread_local uint64_t g_lamp_update_frame_number = 0;
inline thread_local bool g_mirror_prep_active = false;
inline thread_local bool g_skip_mirror_prep_light_update = false;

// The lamp hook uses this decision for both the main and mirror views. The
// mirror flag is set only when mirror prep would repeat a main-view update.
inline bool ShouldRunLampUpdate(const MainViewLampUpdateSet& main_view_updates, uint32_t car,
                               bool mirror_prep_active, bool skip_mirror_update) {
  return !mirror_prep_active || !skip_mirror_update || !main_view_updates.Contains(car);
}

template <typename Update>
inline bool RunLampUpdate(MainViewLampUpdateSet& main_view_updates, uint32_t car,
                          bool mirror_prep_active, bool skip_mirror_update, Update update,
                          LampUpdateCounter* counter = nullptr) {
  if (!ShouldRunLampUpdate(main_view_updates, car, mirror_prep_active, skip_mirror_update)) return false;
  update();
  if (!mirror_prep_active) main_view_updates.Record(car);
  if (counter) counter->Record(car, mirror_prep_active ? LampUpdateView::kMirror : LampUpdateView::kMain);
  return true;
}

template <typename Frame>
inline void RunLampUpdateFrame(MainViewLampUpdateSet& main_view_updates, LampUpdateCounter& counter,
                               uint64_t& frame_number, Frame frame) {
  main_view_updates.Reset();
  counter.Reset();
  ++frame_number;
  frame();
}

// The lamp update also puts the car's lamp and neon lights (the pool on the road among them) into the light list the
// main view draws. The mirror runs in only some frames and sees cars the main view does not, so whatever it put there
// would be on the road in one frame and gone in the next. Its update changes the car, never the list.
template <typename Add>
inline bool RunLightRegistration(bool mirror_prep_active, Add add) {
  if (mirror_prep_active) return false;
  add();
  return true;
}

class MirrorPrepLightUpdateScope {
 public:
  explicit MirrorPrepLightUpdateScope(bool main_view_update_ran)
      : previous_skip_(g_skip_mirror_prep_light_update), previous_active_(g_mirror_prep_active) {
    g_skip_mirror_prep_light_update = previous_skip_ || main_view_update_ran;
    g_mirror_prep_active = true;
  }
  ~MirrorPrepLightUpdateScope() {
    g_skip_mirror_prep_light_update = previous_skip_;
    g_mirror_prep_active = previous_active_;
  }
  MirrorPrepLightUpdateScope(const MirrorPrepLightUpdateScope&) = delete;
  MirrorPrepLightUpdateScope& operator=(const MirrorPrepLightUpdateScope&) = delete;

 private:
  bool previous_skip_;
  bool previous_active_;
};

// ---------------------------------------------------------------------------
// 1. the three states
// ---------------------------------------------------------------------------

// What decides the state, read when a hook runs: the guest half's switch (mcla_gpu_mirror_view != 0 and the Plume renderer: the host's own switch), the player's HUD mirror (rearview) and the
// host's request that the side mirrors need the view.
struct Mode {
  bool shared = false;     // the guest half is on
  bool hud = false;        // the HUD mirror is switched on (rearview)
  bool side_need = false;  // the host's request: the side mirrors need the view (only counts while `shared`)
};

// The side mirrors' need as the guest acts on it: the guest half is on, the host says it redirects the phase (a phase run for the side mirrors with nothing to catch its draws would put an
// unframed mirror picture into the main target), and the host's request says the side mirrors need the view. MirrorView::BeginFrame copies
// mirror_glass::SideNeed into that request. The guest reads the request alone.
inline bool EffectiveSideNeed(bool shared, const vlink::Request& req) { return shared && req.redirect && req.side_need; }

// Is the camera step's own clear skipped (the first sub_82178C40 of sub_82307F28, 0x82307F8C: colour 0xFFFF0000, depth 0.0, stencil, over the rectangle of the MAIN target at the colour
// pass's begin)? When the host redirects the phase the rectangle is not the phase's any more: left alone it stays red with depth 0 under the HUD stamp (or, for the side mirrors' phase,
// bare on the screen with nothing to cover it), and the host effects would see depth 0 there. The phase's own begin clear (sub_82308178) is the one the host redirects.
inline bool SkipCameraClear(bool shared, const vlink::Request& req) { return shared && req.redirect; }

// Does the guest ask for the mirror's phase (and keep its rectangle, its racers and its camera)? The HUD mirror, or the side mirrors while the guest half is on.
inline bool PhaseWanted(const Mode& m) { return m.hud || (m.shared && m.side_need); }

// THE WORLD OFF. The photo album and other screens that show their own pictures switch the world off (DisableCity): they decode those pictures into memory the world's passes resolve
// into, so nothing may draw. The game then asks for exactly one phase mask (0x28000000), and its city update (sub_822F3BD8) leaves the mask alone only while it is exactly that: with any
// other bit it puts the shadow phases back, and the world is drawn over the screen's pictures (noise in the album). The mirror's bit can stay in the mask two ways, and both rules below
// keep it out: the mirror's update queued it before DisableCity ran (the new mask is (mask & ~clear) | set, so a queued bit survives the clear), or a held frame of the cadence took the
// bit out on the render thread and put it back after the mask had already been replaced.
struct PhaseChange {
  uint32_t clear;
  uint32_t set;
};

// The queued change the game is about to apply (renderer + 428 and + 424, sub_822E5B60).
inline PhaseChange ApplyWithWorld(PhaseChange queued, bool world_off, uint32_t mirror_bit) {
  if (world_off) {
    queued.clear |= mirror_bit;
    queued.set &= ~mirror_bit;
  }
  return queued;
}

// Does a held frame put the mirror's bit back into the mask?
inline bool PutHeldBitBack(bool world_off) { return !world_off; }

// The phase is asked for with the HUD form hidden: the side mirrors only. No frame, no stamp.
inline bool SideOnly(const Mode& m) { return !m.hud && m.shared && m.side_need; }

// The answer to mcRearView::update's two visibility questions (0x82233C58: the alpha ramp and the phase request; 0x82233CE8: the consumer's active byte). `game_visible` is what the game's
// own widget said. Off, a hidden HUD mirror answers "hidden" (the game never asks for the phase: the cost of a switched-off mirror is nothing); the side mirrors' need makes it "visible"
// whatever the HUD form says, so a hidden HUD does not take the side mirrors' view away.
inline bool PhaseVisible(const Mode& m, bool game_visible) {
  if (m.shared && m.side_need) {
    return true;
  }
  return m.hud ? game_visible : false;
}

// Is the form's frame (the white rectangle around the stamp) read as hidden at 0x82234148 (its alpha reads 0)? Off: when the HUD mirror is off, as before. With the guest half on also
// while the HUD form is hidden (the phase may be running for the side mirrors, whose alpha the game then ramps up: nothing of the form may show).
inline bool FrameHidden(const Mode& m, bool form_visible) {
  if (!m.hud) {
    return true;
  }
  return m.shared && !form_visible;
}

// Does the host draw the HUD stamp into the rectangle? The HUD mirror on and its form visible.
inline bool HudStamp(const Mode& m, bool form_visible) { return m.hud && form_visible; }

// Is the HUD mirror's picture on the screen, the guest's own mirror or the host's stamp? `cabin_hides`: the shared
// view's HUD mirror is hidden while the cockpit's mirror shows the same picture.
inline bool HudOnScreen(const Mode& m, bool form_visible, bool cabin_hides) {
  return HudStamp(m, form_visible) && !(m.shared && cabin_hides);
}

// Do the racers' cars join the phase (CARS IN REAR VIEW)? The player's setting, or the side mirrors' need: a side mirror that never shows the car alongside is not a mirror. One view
// serves both readers, so the HUD mirror's stamp also holds the racers when it is active.
inline bool CarsInView(const Mode& m, bool cars_setting) { return cars_setting || (m.shared && m.side_need); }

// ---------------------------------------------------------------------------
// 2. the markers
// ---------------------------------------------------------------------------

// The phase loop (sub_822E6408) runs the begin step of EVERY phase every frame and its end step too; the mirror's begin step (sub_82308178) is reached whenever the renderer's phase mask has
// the mirror's bit, the HUD mirror up or not, and does nothing unless the pass's active byte is set. The tracker sends a BEGIN for a tracked, requested phase with the consumer active.
// An END goes out for every BEGIN, once; a BEGIN that finds one open is ignored (counted); the frame's start closes one
// whose end never came. A HELD frame (the cadence took the phase out) sends the two back to back, an empty phase at the place the phase would have ended: the host then draws its stamp from
// the picture it kept. Without an end marker, the host draws no stamp.
class MarkerTracker {
 public:
  bool open() const { return open_; }

  // Returns the marker to send (vlink::kMarkerBegin) or 0.
  uint32_t OnBegin(bool shared, bool phase_requested, bool consumer_active) {
    if (!shared || !phase_requested || !consumer_active) {
      ++not_run_;
      return 0;
    }
    if (open_) {
      ++nested_;
      return 0;
    }
    open_ = true;
    ++begun_;
    return vlink::kMarkerBegin;
  }

  // After the mirror's end callback (0x822E6908 with r30 = the mirror's phase). Returns vlink::kMarkerEnd when a bracket is open.
  uint32_t OnEnd() {
    if (!open_) {
      return 0;
    }
    open_ = false;
    ++ended_;
    return vlink::kMarkerEnd;
  }

  // The mirror's phase end step on a frame whose phase was held (the cadence took the mirror's bit out) with the guest half on, and nothing open: true = send BEGIN and END back to back.
  bool OnHeldFrame(bool shared, bool held_this_frame) {
    if (!shared || !held_this_frame || open_) {
      return false;
    }
    ++held_pairs_;
    return true;
  }

  // The start of a frame (the phase loop's first look): a bracket still open lost its end.
  uint32_t OnFrameStart() {
    if (!open_) {
      return 0;
    }
    open_ = false;
    ++closed_late_;
    return vlink::kMarkerEnd;
  }

  uint64_t begun() const { return begun_; }
  uint64_t ended() const { return ended_; }
  uint64_t closed_late() const { return closed_late_; }
  uint64_t nested() const { return nested_; }
  uint64_t not_run() const { return not_run_; }
  uint64_t held_pairs() const { return held_pairs_; }

 private:
  bool open_ = false;
  uint64_t begun_ = 0;
  uint64_t ended_ = 0;
  uint64_t closed_late_ = 0;
  uint64_t nested_ = 0;
  uint64_t not_run_ = 0;
  uint64_t held_pairs_ = 0;
};

// ---------------------------------------------------------------------------
// 3. the camera
// ---------------------------------------------------------------------------

inline constexpr double kPi = 3.14159265358979323846;
inline constexpr float kMinFieldDeg = 5.0f;    // a requested field outside these is not believed: the game's own stays
inline constexpr float kMaxFieldDeg = 170.0f;
inline constexpr double kMinAspect = 0.2;
inline constexpr double kMaxAspect = 20.0;

// The horizontal field (degrees) of a camera with the vertical field `vfov_deg` and aspect w/h (the game's projection: the half width's tangent is the half height's times the aspect,
// sub_8217CB68: [cam+716] = [cam+712] x aspect). 0 for input that is not a field.
inline float HorizontalFovDeg(float vfov_deg, float aspect) {
  if (!(vfov_deg > 0.0f) || !(aspect > 0.0f) || !std::isfinite(vfov_deg) || !std::isfinite(aspect) || vfov_deg >= 180.0f) {
    return 0.0f;
  }
  const double half_v = double(vfov_deg) * 0.5 * kPi / 180.0;
  return float(2.0 * std::atan(std::tan(half_v) * double(aspect)) * 180.0 / kPi);
}

// The field (degrees across) the HUD mirror shows WITHOUT any request from the host: the game's own camera call, narrowed by the debug option rearview_fov_scale (the cheap mirror's B) as the build
// below does when the host asks for nothing. The host's HUD stamp cuts exactly this field out of a wider view (CameraFacts::retail_hfov_deg, mirror_view::HudCrop), so the HUD mirror looks as it did.
inline float HudFieldDeg(float game_fov_deg, float game_aspect, double fov_scale) {
  return HorizontalFovDeg(larecomp::rearview_cheap::FieldOfView(game_fov_deg, fov_scale), game_aspect);
}

struct Camera {
  float fov_deg;     // sub_8217D460's f1: the vertical field in degrees
  float aspect;      // its f2: width over height
  bool applied;      // the host's request was used
};

// The camera the guest builds: the host's field (hfov across, vfov up) when it asked for one and it is a believable field, else the game's own, unchanged. The aspect is the one that gives
// the requested field across for the requested field up.
inline Camera SharedCamera(float game_fov_deg, float game_aspect, const vlink::Request& req) {
  const Camera game{game_fov_deg, game_aspect, false};
  if (!req.has_field()) {
    return game;
  }
  if (!(req.hfov_deg >= kMinFieldDeg && req.hfov_deg <= kMaxFieldDeg) || !(req.vfov_deg >= kMinFieldDeg && req.vfov_deg <= kMaxFieldDeg)) {
    return game;
  }
  const double tan_h = std::tan(double(req.hfov_deg) * 0.5 * kPi / 180.0);
  const double tan_v = std::tan(double(req.vfov_deg) * 0.5 * kPi / 180.0);
  const double aspect = tan_h / tan_v;
  if (!std::isfinite(aspect) || aspect < kMinAspect || aspect > kMaxAspect) {
    return game;
  }
  return Camera{req.vfov_deg, float(aspect), true};
}

// What the hook at the mirror camera's build writes back (sub_8217D460's f1, f2, f4): the shared view's field when the guest half is on and the host asked for one (the debug field scale
// is NOT applied to it: it would break the host's lookup and crop math), else the game's own field narrowed by the cheap option's scale as before; the far plane pulled in by the cheap
// option either way (it changes what is drawn, not the picture's geometry). With the guest half off and both cheap options off it is the game's own, bit for bit.
struct CameraBuild {
  float fov_deg;
  float aspect;
  float far_m;
  bool applied;  // the host's request was used
};
inline CameraBuild BuildCamera(float game_fov_deg, float game_aspect, float game_far_m, bool shared_on, const vlink::Request& req, double fov_scale, double far_wanted_m) {
  Camera c{game_fov_deg, game_aspect, false};
  if (shared_on) {
    c = SharedCamera(game_fov_deg, game_aspect, req);
  }
  if (!c.applied) {
    c.fov_deg = larecomp::rearview_cheap::FieldOfView(c.fov_deg, fov_scale);
  }
  return CameraBuild{c.fov_deg, c.aspect, larecomp::rearview_cheap::FarPlane(game_far_m, far_wanted_m), c.applied};
}

// ---------------------------------------------------------------------------
// 4. the cadence
// ---------------------------------------------------------------------------

// The view is redrawn every Nth frame: the larger of the debug setting (rearview_every, 1 to 8) and, with the guest half on, the host's (the class's cadence). Never under 1, never over 8.
inline int EffectiveEvery(int setting_every, const vlink::Request& req, bool shared) {
  int every = std::clamp(setting_every, 1, int(vlink::kMaxEvery));
  if (shared) {
    every = std::max(every, int(std::clamp<uint32_t>(req.every, 1, vlink::kMaxEvery)));
  }
  return every;
}

}  // namespace larecomp::rearview_shared
