// A check of the gameplay cameras' mouse look geometry (camera_orbit_core.h) that needs no game.
//   cmake --build <dir> --target larecomp_camera_orbit_test, then run it (exit 0 = passed).
//   larecomp_camera_orbit_test <cam_orbit.csv>   also replays a recording made in the game with cam_orbit_record on, checks the same rules on every
//                                                 recorded frame and prints how far from the car's middle the OLD look's "zero" sat on them.
// Or by hand: clang++ -std=c++20 -I src/mc_engine src/mc_engine/camera/camera_orbit_test.cpp -o camera_orbit_test

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "camera/camera_orbit_core.h"

namespace {

using namespace larecomp::camorbit;

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const char* what, int line) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAILED line %d: %s\n", line, what);
  }
}
#define CHECK(cond) Check((cond), #cond, __LINE__)

bool Near(float a, float b, float eps) { return std::fabs(a - b) <= eps; }
bool NearV(const V3& a, const V3& b, float eps) { return Len(Sub(a, b)) <= eps; }
float HDist(const V3& a, const V3& b) { return HorizLen(Sub(a, b)); }

constexpr float kPi = 3.14159265f;

// A chase boom: car at `car` heading along `heading` (radians about Y, 0 = +Z), camera `back` behind and `up` above, look-at `ahead` in front of the
// car and `lift` above its middle -- the shape of the real booms (the view line does not pass through the car's middle).
In Chase(const V3& car, float heading, float back, float up, float ahead, float lift) {
  const V3 fwd = RotY({0, 0, 1}, heading);
  In in;
  in.pivot = car;
  in.pos = Add(car, Add(Scale(fwd, -back), V3{0, up, 0}));
  in.look = Add(car, Add(Scale(fwd, ahead), V3{0, lift, 0}));
  return in;
}

void TestIdentity() {
  Params p;
  for (float heading : {0.0f, 1.0f, -2.5f}) {
    In in = Chase({100, 5, -40}, heading, 6.0f, 1.8f, 3.0f, 0.8f);
    Out o = Apply(in, 0.0f, 0.0f, p);
    CHECK(o.mode == Mode::Orbit);
    // Bit for bit: no look means the game's camera, untouched.
    CHECK(std::memcmp(&o.pos, &in.pos, sizeof(V3)) == 0);
    CHECK(std::memcmp(&o.look, &in.look, sizeof(V3)) == 0);
  }
}

// THE BUG REPORT: the zero point has to be the car's exact middle. Half a turn puts the camera on the opposite side of the car, through its middle:
// the middle of the old and the new camera position is the car, whatever the boom's distance and wherever the look-at target sits.
void TestHalfTurnThroughTheMiddle() {
  Params p;
  for (float back : {4.5f, 6.0f, 9.0f, 14.0f}) {
    for (float ahead : {-1.0f, 0.0f, 3.0f, 8.0f}) {
      In in = Chase({12, 0.6f, 30}, 0.7f, back, 1.8f, ahead, 0.8f);
      Out o = Apply(in, kPi, 0.0f, p);
      CHECK(o.mode == Mode::Orbit);
      const V3 mid = Scale(Add(in.pos, o.pos), 0.5f);
      CHECK(HDist(mid, in.pivot) < 1.0e-3f);
      CHECK(Near(o.pos.y, in.pos.y, 1.0e-4f));  // yaw does not change the height
    }
  }
}

// Any yaw keeps the camera at the boom's own distance from the car's middle, and the look-at target turns with it (same angle, same pivot).
void TestYawKeepsDistance() {
  Params p;
  In in = Chase({-300, 2, 80}, -1.2f, 7.0f, 2.0f, 4.0f, 1.0f);
  const float d0 = Len(Sub(in.pos, in.pivot));
  const float h0 = HDist(in.pos, in.pivot);
  const float l0 = Len(Sub(in.look, in.pivot));
  const float pl0 = Len(Sub(in.look, in.pos));
  for (float yaw = -3.0f; yaw <= 3.0f; yaw += 0.25f) {
    Out o = Apply(in, yaw, 0.0f, p);
    CHECK(Near(Len(Sub(o.pos, in.pivot)), d0, 1.0e-3f));
    CHECK(Near(HDist(o.pos, in.pivot), h0, 1.0e-3f));
    CHECK(Near(Len(Sub(o.look, in.pivot)), l0, 1.0e-3f));
    CHECK(Near(Len(Sub(o.look, o.pos)), pl0, 1.0e-3f));  // the view still looks at the same thing from the same distance
    // The arm turned by exactly `yaw`.
    const V3 a = Sub(in.pos, in.pivot), b = Sub(o.pos, in.pivot);
    const float turned = std::atan2(a.x * b.z - a.z * b.x, a.x * b.x + a.z * b.z);  // signed angle from a to b about Y
    CHECK(Near(std::fabs(turned), std::fabs(yaw), 1.0e-3f));
  }
}

// The same sign as the old look: RotY(+yaw) on the arm.
void TestYawSign() {
  Params p;
  In in = Chase({0, 0, 0}, 0.0f, 6.0f, 2.0f, 3.0f, 1.0f);  // camera at (0, 2, -6)
  Out o = Apply(in, 0.5f, 0.0f, p);
  const V3 want = RotY(Sub(in.pos, in.pivot), 0.5f);
  CHECK(NearV(Sub(o.pos, in.pivot), want, 1.0e-4f));
}

// Pitch raises the camera about the car's middle, keeps its distance, never rolls (the yaw of the arm stays), and stops at the limits.
void TestPitch() {
  Params p;
  p.min_elev = 0.0f;
  p.max_elev = 1.0f;
  In in = Chase({5, 0.5f, 5}, 2.0f, 6.0f, 1.5f, 3.0f, 0.8f);
  const V3 arm0 = Sub(in.pos, in.pivot);
  const float e0 = Elevation(arm0);
  const float d0 = Len(arm0);

  Out up = Apply(in, 0.0f, 0.3f, p);
  CHECK(up.pos.y > in.pos.y);
  CHECK(Near(Elevation(Sub(up.pos, in.pivot)), e0 + 0.3f, 1.0e-3f));
  CHECK(Near(Len(Sub(up.pos, in.pivot)), d0, 1.0e-3f));
  const V3 arm1 = Sub(up.pos, in.pivot);
  CHECK(Near(std::atan2(arm1.x, arm1.z), std::atan2(arm0.x, arm0.z), 1.0e-3f));  // same heading: no roll, no yaw

  Out top = Apply(in, 0.0f, 5.0f, p);
  CHECK(Near(Elevation(Sub(top.pos, in.pivot)), 1.0f, 1.0e-3f));
  Out bottom = Apply(in, 0.0f, -5.0f, p);
  CHECK(Near(Elevation(Sub(bottom.pos, in.pivot)), 0.0f, 1.0e-3f));

  // A base camera already below the floor is not pushed up by a pitch that goes further down, and not dragged down either.
  In low = Chase({5, 0.5f, 5}, 2.0f, 6.0f, -0.5f, 3.0f, 0.8f);
  Out lo = Apply(low, 0.0f, -0.2f, p);
  CHECK(NearV(lo.pos, low.pos, 1.0e-5f));
}

// A camera mounted on the car turns where it sits: the position never moves, the look-at swings round it at the same distance.
void TestInPlace() {
  Params p;
  // The bumper: ~2 units ahead of the middle, below the inplace distance.
  In bumper = Chase({0, 0.5f, 0}, 0.3f, -2.0f, 0.3f, 20.0f, 0.3f);
  CHECK(Classify(bumper, p) == Mode::InPlace);
  const float l0 = Len(Sub(bumper.look, bumper.pos));
  for (float yaw : {-3.0f, -0.4f, 1.1f, 3.1f}) {
    Out o = Apply(bumper, yaw, 0.2f, p);
    CHECK(o.mode == Mode::InPlace);
    CHECK(std::memcmp(&o.pos, &bumper.pos, sizeof(V3)) == 0);
    CHECK(Near(Len(Sub(o.look, o.pos)), l0, 1.0e-3f));
  }
  // Positive pitch tips the view down; the limit holds.
  Out down = Apply(bumper, 0.0f, 0.3f, p);
  CHECK(down.look.y < bumper.look.y);
  Out floor = Apply(bumper, 0.0f, 10.0f, p);
  CHECK(Near(Elevation(Sub(floor.look, floor.pos)), -p.view_pitch_limit, 1.0e-3f));
  // The game's own mounted flag wins even when the camera sits far from the pivot.
  In flagged = Chase({0, 0, 0}, 0.0f, 6.0f, 2.0f, 3.0f, 1.0f);
  flagged.mounted_flag = true;
  CHECK(Classify(flagged, p) == Mode::InPlace);
}

// A pivot that is not the car (unset, far away, not finite) falls back to orbiting the look-at target rather than flinging the camera.
void TestPivotFallback() {
  Params p;
  In in = Chase({0, 0, 0}, 0.0f, 6.0f, 2.0f, 3.0f, 1.0f);
  in.pivot = {5000, 0, 5000};
  Out o = Apply(in, 1.0f, 0.0f, p);
  CHECK(o.mode == Mode::OrbitLookAt);
  CHECK(NearV(o.look, in.look, 1.0e-4f));
  CHECK(Near(Len(Sub(o.pos, in.look)), Len(Sub(in.pos, in.look)), 1.0e-3f));
  in.pivot = {NAN, 0, 0};
  CHECK(Classify(in, p) == Mode::OrbitLookAt);
  in.pos = {INFINITY, 0, 0};
  CHECK(Classify(in, p) == Mode::Skipped);
}

// A car driving a curve with the mouse held at a fixed angle: the camera stays at the same offset from the car in the car's own frame every frame.
void TestDrivingSteadyLook() {
  Params p;
  V3 car{0, 0.5f, 0};
  float heading = 0.0f;
  V3 first_local{};
  for (int f = 0; f < 600; ++f) {
    heading += 0.01f;
    car = Add(car, Scale(RotY({0, 0, 1}, heading), 0.6f));
    In in = Chase(car, heading, 6.5f, 1.9f, 3.0f, 0.8f);
    Out o = Apply(in, 1.2f, 0.1f, p);
    const V3 local = RotY(Sub(o.pos, car), -heading);
    if (f == 0) first_local = local;
    CHECK(NearV(local, first_local, 2.0e-3f));
  }
}

// What the OLD look did with the same frames: the guessed centre 7.5 along the view line misses the car's middle by the difference between the boom's
// real geometry and the guess. Kept as a test so the reason for the change stays measurable.
void TestOldCentreMissed() {
  In near = Chase({0, 0.5f, 0}, 0.0f, 5.0f, 1.6f, 3.0f, 0.8f);
  In far = Chase({0, 0.5f, 0}, 0.0f, 10.0f, 2.5f, 3.0f, 0.8f);
  const float miss_near = HDist(OldOrbitCentre(near.pos, near.look, 7.5f), near.pivot);
  const float miss_far = HDist(OldOrbitCentre(far.pos, far.look, 7.5f), far.pivot);
  std::printf("old look's centre vs the car's middle: near boom %.2f, far boom %.2f (new: 0)\n", miss_near, miss_far);
  CHECK(miss_near > 1.0f);  // in front of the car: the bonnet
  CHECK(miss_far > 1.0f);   // behind it: the boot
}

// The garage car view: the camera orbits the car's middle and always aims at it, so the middle projects on the optical axis at every yaw
// and elevation, and the arm keeps its length.
void TestGarageOrbitAimsAtTheMiddle() {
  const V3 pivot{861.7735f, 16.9904f + 0.645f, -809.7142f};
  const float radius = 6.394f;
  const float floor = 16.9904f;
  const float min_elev = FloorElevation(pivot, radius, floor, 0.15f);
  CHECK(min_elev < 0.0f && min_elev > -0.2f);
  for (float yaw = -6.0f; yaw <= 6.0f; yaw += 0.37f) {
    for (float elev = min_elev; elev <= 1.25f; elev += 0.13f) {
      const AimedPose pose = AimedOrbit(pivot, radius, yaw, elev);
      const V3 delta = Sub(pivot, pose.pos);
      const V3 forward = Scale(pose.back, -1.0f);
      CHECK(Near(Len(delta), radius, 1.0e-3f));
      CHECK(std::fabs(Dot(delta, pose.right)) < 1.0e-3f);
      CHECK(std::fabs(Dot(delta, pose.up)) < 1.0e-3f);
      CHECK(Dot(delta, forward) > radius - 1.0e-3f);
      CHECK(pose.pos.y >= floor + 0.15f - 1.0e-4f);
    }
  }
}

// The game's car-view camera for the tests: it looks at its own target, not at the car's middle.
GarageRaw GameCam(const V3& target, float dist, float yaw, float elevation) {
  const AimedPose p = AimedOrbit(target, dist, yaw, elevation);
  return {p.pos, p.back};
}

void TestGarageStep() {
  GarageOrbit g; const V3 pivot{0.0f, 0.8f, 0.0f}, cam{0.0f, 1.7f, -6.4f};  // an arm short enough for the full angle
  const GarageRaw seat{cam, {0.0f, 0.0f, -1.0f}};
  CHECK(LatchGarageOrbit(g, pivot, 0.0f, seat));
  const V3 arm = Sub(cam, pivot);
  CHECK(Near(g.radius, Len(arm), 1e-5f) && Near(g.base_elevation, Elevation(arm), 1e-6f));
  CHECK(Near(GaragePose(g).pos.z, cam.z, 1e-4f) && Near(GaragePose(g).pos.y, cam.y, 1e-4f));
  const float yaw0 = g.yaw, elev0 = g.elevation;
  for (uint8_t b : {uint8_t(123), uint8_t(127), uint8_t(128), uint8_t(132)}) {
    StepGarageOrbit(g, b, b, 1.0f / 60.0f); CHECK(g.yaw == yaw0 && g.elevation == elev0);
  }
  StepGarageOrbit(g, 255, 127, 1.0f / 60.0f); CHECK(g.yaw > yaw0);
  g.yaw = 0.0f; StepGarageOrbit(g, 0, 127, 1.0f / 60.0f); CHECK(g.yaw < 0.0f);
  // A stick that rests off centre, by up to a fifth of its range on either axis or both, never turns the view; a light deliberate push does,
  // and the further the faster, to the same speed as before at full.
  auto byte_at = [](float level) { return uint8_t(127.5f + level * 127.0f + 0.5f); };
  CHECK(LatchGarageOrbit(g, pivot, 0.0f, seat));
  TurnGarageOrbit(g, 0.0f, 0.2f);
  const float rest_yaw = g.yaw, rest_elev = g.elevation;
  for (float level : {0.02f, 0.05f, 0.10f, 0.15f, 0.20f}) {
    for (uint8_t x : {byte_at(level), byte_at(-level), byte_at(0.0f)}) {
      for (uint8_t y : {byte_at(level), byte_at(-level), byte_at(0.0f)}) {
        for (int i = 0; i < 180; ++i) StepGarageOrbit(g, x, y, 1.0f / 60.0f);
        CHECK(g.yaw == rest_yaw && g.elevation == rest_elev);
      }
    }
  }
  CHECK(GarageAxis(255) == 1.0f && GarageAxis(0) == -1.0f);
  CHECK(GarageAxis(byte_at(0.4f)) > 0.0f && GarageAxis(byte_at(0.4f)) < 0.2f);
  CHECK(GarageAxis(byte_at(0.6f)) > GarageAxis(byte_at(0.4f)) && GarageAxis(byte_at(-0.4f)) < 0.0f);
  CHECK(LatchGarageOrbit(g, pivot, 0.0f, seat));
  for (int i = 0; i < 240; ++i) StepGarageOrbit(g, 127, 255, 1.0f / 60.0f);
  CHECK(Near(g.elevation, g.base_elevation, 1e-5f));
  for (int i = 0; i < 240; ++i) StepGarageOrbit(g, 127, 0, 1.0f / 60.0f);
  CHECK(Near(g.elevation, 0.773f, 1e-5f));
  GarageOrbit h;
  CHECK(LatchGarageOrbit(h, {5.0f, 1.2f, -3.0f}, -1.0f, {{9.0f, 2.5f, 1.0f}, {0.7f, 0.1f, 0.7f}}));
  CHECK(h.yaw == 0.0f && Near(h.elevation, h.base_elevation, 1e-6f) &&
        Near(h.radius, Len(Sub({9.0f, 2.5f, 1.0f}, {5.0f, 1.2f, -3.0f})), 1e-5f));
  // The mouse's drag turns by the angle given, with the stick's height limits.
  CHECK(LatchGarageOrbit(g, pivot, 0.0f, seat));
  TurnGarageOrbit(g, 0.25f, 0.1f);
  CHECK(Near(g.yaw, 0.25f, 1e-6f) && Near(g.elevation, g.base_elevation + 0.1f, 1e-6f));
  TurnGarageOrbit(g, 0.0f, 9.0f);
  CHECK(Near(g.elevation, 0.773f, 1e-5f));
  TurnGarageOrbit(g, -9.0f, -9.0f);
  CHECK(Near(g.yaw, -8.75f, 1e-5f) && Near(g.elevation, g.base_elevation, 1e-5f));
  GarageOrbit low;
  CHECK(LatchGarageOrbit(low, pivot, 0.0f, {{0.0f, 0.05f, -6.4f}, {0.0f, 0.0f, -1.0f}}));
  for (int i = 0; i < 240; ++i) StepGarageOrbit(low, 127, 255, 1.0f / 60.0f);
  CHECK(Near(GaragePose(low).pos.y, 0.15f, 1e-3f));
}

// Zoomed out and raised, the camera stops at the height the game's own garage camera stops at, at any zoom and without a jump.
void TestGarageHeight() {
  const V3 docs{-62.87f, -18.79f, 1338.45f}, hollywood{861.77f, 17.64f, -809.71f};
  const float floor_below = 0.81f;  // the car's middle above its floor, as measured
  for (const V3& pivot : {docs, hollywood}) {
    GarageOrbit g;
    const float floor = pivot.y - floor_below;
    const AimedPose seat = AimedOrbit(pivot, 6.4f, 0.4f, 0.0f);
    CHECK(LatchGarageOrbit(g, pivot, floor, {seat.pos, seat.back}));
    float last = GaragePose(g).pos.y;
    for (int i = 0; i < 240; ++i) {
      StepGarageOrbit(g, 127, 0, 1.0f / 60.0f);
      CHECK(GaragePose(g).pos.y >= last - 1.0e-4f);
      last = GaragePose(g).pos.y;
    }
    // Zoom all the way out and back in while raised.
    for (float radius = 3.0f; radius <= 8.6f; radius += 0.05f) {
      g.radius = radius;
      StepGarageOrbit(g, 127, 0, 1.0f / 60.0f);
      const float height = GaragePose(g).pos.y - floor;
      CHECK(height <= kGarageCameraHeight + 1.0e-3f);
      // Zoomed in, the angle stops the camera first; zoomed out, the height does.
      if (radius * std::sin(0.773f) + floor_below < kGarageCameraHeight) CHECK(Near(g.elevation, 0.773f, 1e-5f));
      else CHECK(std::fabs(height - kGarageCameraHeight) < 1.0e-3f);
    }
    last = GaragePose(g).pos.y;
    for (float radius = 8.6f; radius >= 3.0f; radius -= 0.05f) {
      g.radius = radius;
      StepGarageOrbit(g, 127, 0, 1.0f / 60.0f);
      CHECK(std::fabs(GaragePose(g).pos.y - last) < 0.2f);
      last = GaragePose(g).pos.y;
    }
  }
}

void TestGarageRelatch() {
  GarageOrbit g;
  const V3 pivot{0.0f, 0.8f, 0.0f}, origin{0.0f, 0.0f, 0.0f}, up{0.0f, 1.0f, 0.0f}, target{1.2f, 0.5f, 0.8f};
  const GarageRaw raw = GameCam(target, 6.4f, 0.40f, 0.10f);
  CHECK(LatchGarageOrbit(g, pivot, 0.0f, raw));
  CHECK(!GarageNeedsRelatch(g, 7, origin, up, 7, origin, up, &raw));
  CHECK(GarageNeedsRelatch(g, 7, origin, up, 8, origin, up, &raw));  // another car
  CHECK(GarageNeedsRelatch(g, 7, origin, up, 7, {0.06f, 0.0f, 0.0f}, up, &raw));  // car moved
  CHECK(GarageNeedsRelatch(g, 7, origin, up, 7, origin, {0.2f, 0.9f, 0.0f}, &raw));  // car tilted
  CHECK(GarageNeedsRelatch(g, 7, origin, up, 7, origin, up, nullptr) == false);
  // The game changes its own framing while the car stays put: it turns, raises, or moves its target sideways.
  const GarageRaw yawed = GameCam(target, 6.4f, 0.65f, 0.10f), raised = GameCam(target, 6.4f, 0.40f, 0.35f),
                  panned = GameCam({1.6f, 0.5f, 0.8f}, 6.4f, 0.40f, 0.10f), lifted = GameCam({1.2f, 0.9f, 0.8f}, 6.4f, 0.40f, 0.10f);
  for (const GarageRaw* framing : {&yawed, &raised, &panned, &lifted})
    CHECK(GarageNeedsRelatch(g, 7, origin, up, 7, origin, up, framing));
  // Every zoom stays on the line, however far.
  for (float dist = 2.5f; dist <= 9.0f; dist += 0.5f) {
    const GarageRaw zoomed = GameCam(target, dist, 0.40f, 0.10f);
    CHECK(!GarageNeedsRelatch(g, 7, origin, up, 7, origin, up, &zoomed));
  }
  // Our own drag moves the game's pose too; syncing it is not a re-frame.
  GarageSyncRaw(g, yawed);
  CHECK(!GarageNeedsRelatch(g, 7, origin, up, 7, origin, up, &yawed));
  // A slow game re-frame (30 eased steps) through the real call order crosses the held line.
  GarageOrbit h;
  CHECK(LatchGarageOrbit(h, pivot, 0.0f, raw));
  bool relatched = false;
  for (int i = 1; i <= 30 && !relatched; ++i) {
    const GarageRaw eased = GameCam(target, 6.4f, 0.40f, 0.10f + 0.25f * float(i) / 30.0f);
    relatched = GarageNeedsRelatch(h, 7, origin, up, 7, origin, up, &eased);
    if (!relatched) GarageObserveRaw(h, eased, false, 1.0f / 60.0f);
  }
  CHECK(relatched);
  // A real re-latch from a higher framing keeps the seated angle as the lowest one.
  const float seated = h.base_elevation;
  CHECK(LatchGarageOrbit(h, pivot, 0.0f, GameCam(target, 6.4f, 1.20f, 0.60f)));
  CHECK(h.elevation > seated + 0.3f && h.base_elevation == seated);
  for (int i = 0; i < 240; ++i) StepGarageOrbit(h, 127, 255, 1.0f / 60.0f);
  CHECK(Near(h.elevation, seated, 1e-5f));
  // The settle window is time based (~0.15 s of clamped dt), not a frame count.
  const GarageRaw jumped = GameCam(target, 6.4f, 0.40f, 0.45f);
  int frames = 0;
  for (const float fps : {30.0f, 144.0f}) {
    GarageOrbit w;
    CHECK(LatchGarageOrbit(w, pivot, 0.0f, raw));
    GarageObserveRaw(w, raw, true, 1.0f / fps);
    int step = 0;
    while (w.idle_sync_time < kGarageSettleSeconds && step < 1000) {
      CHECK(GarageRawForRelatch(w, true, jumped) == nullptr);  // deleting the window offers raw here
      GarageObserveRaw(w, jumped, false, 1.0f / fps);
      ++step;
    }
    CHECK(GarageRawForRelatch(w, true, jumped) == &jumped);
    CHECK(GarageRawForRelatch(w, false, jumped) == nullptr);
    CHECK(!GarageNeedsRelatch(w, 7, origin, up, 7, origin, up, &jumped));  // absorbed, reference synced
    const GarageRaw later = GameCam(target, 6.4f, 0.40f, 0.70f);
    CHECK(GarageNeedsRelatch(w, 7, origin, up, 7, origin, up, &later));  // after the window it holds
    frames = frames * 1000 + step;
  }
  CHECK(frames == 5022);  // 5 frames at 30 fps, 22 at 144 fps
}

// The reported steps: turn to the highest point, zoom in as close as it goes, and keep turning. The calls are made in the order
// ApplyGarageOrbit makes them. The game's camera turns with the same stick, about its own target.
struct GarageRun {
  const V3 pivot{0.0f, 0.8f, 0.0f}, origin{0.0f, 0.0f, 0.0f}, up{0.0f, 1.0f, 0.0f}, target{1.2f, 0.3f, 0.8f};
  GarageOrbit orbit;
  float dist = 6.4f, yaw = 0.40f, elevation = 0.10f, dt = 0.0f;
  int relatches = 0;
  void Tick(uint8_t rx, uint8_t ry) {
    yaw += GarageAxis(rx) * 2.0f * dt;
    elevation = std::clamp(elevation - GarageAxis(ry) * 2.0f * dt, -0.05f, 0.75f);
    const GarageRaw raw = GameCam(target, dist, yaw, elevation);
    const bool idle = !GarageAxis(rx) && !GarageAxis(ry);
    if (orbit.ready && GarageNeedsRelatch(orbit, 7, origin, up, 7, origin, up, GarageRawForRelatch(orbit, idle, raw))) {
      orbit.ready = false;
      ++relatches;
    }
    if (!orbit.ready) LatchGarageOrbit(orbit, pivot, 0.0f, raw);
    GarageObserveRaw(orbit, raw, !idle, dt);
    GarageTrackRadius(orbit, raw, !idle, zoom_held);
    StepGarageOrbit(orbit, rx, ry, dt);
  }
  bool zoom_held = false;
  // A trigger or the wheel zooming while the stick is where the caller has it.
  void ZoomHeld(float to, float per_frame, uint8_t rx, uint8_t ry) {
    zoom_held = true;
    while (dist != to) {
      dist = to < dist ? std::max(to, dist - per_frame) : std::min(to, dist + per_frame);
      Tick(rx, ry);
    }
    zoom_held = false;
    Tick(rx, ry);
  }
  void Hold(uint8_t rx, uint8_t ry, float seconds) {
    for (int i = 0; i < int(seconds / dt); ++i) Tick(rx, ry);
  }
  void Zoom(float to, float per_frame) {
    while (dist != to) {
      dist = to < dist ? std::max(to, dist - per_frame) : std::min(to, dist + per_frame);
      Tick(127, 127);
    }
    Hold(127, 127, 0.5f);
  }
};

void TestGarageZoom() {
  for (const float fps : {30.0f, 60.0f, 144.0f}) {
    for (const bool fast : {false, true}) {
      GarageRun run;
      run.dt = 1.0f / fps;
      run.Hold(127, 127, 0.5f);
      const float low = run.orbit.elevation, far_radius = run.orbit.radius;
      run.Hold(255, 127, 0.3f);
      for (const uint8_t ry : {uint8_t(0), uint8_t(255)}) run.Hold(127, ry, 2.0f);
      run.Hold(127, 127, 0.5f);
      CHECK(Near(run.orbit.elevation, low, 1e-5f));
      run.Hold(127, 0, 2.0f);
      run.Hold(127, 127, 0.5f);
      const float top = run.orbit.elevation, turned = run.orbit.yaw, per_frame = fast ? 0.2f : 2.0f / fps;
      // Raised all the way, the angle stops the camera or, with an arm this long, the height does.
      CHECK(Near(top, std::min(0.773f, std::asin((kGarageCameraHeight - run.pivot.y) / far_radius)), 1e-4f));
      for (int round = 0; round < 3; ++round) {
        run.Zoom(3.2f, per_frame);
        CHECK(run.orbit.yaw == turned && Near(run.orbit.elevation, top, 1e-4f) && run.orbit.base_elevation == low);
        CHECK(Near(run.orbit.radius, far_radius - 3.2f, 1e-3f));
        // Close in, the range is the same as far out.
        run.Hold(127, 255, 2.0f);
        run.Hold(127, 127, 0.5f);
        CHECK(Near(run.orbit.elevation, low, 1e-5f));
        run.Zoom(6.4f, per_frame);
        CHECK(Near(run.orbit.radius, far_radius, 1e-3f));  // zoomed in high up, out low down
        run.Hold(127, 0, 2.0f);
        run.Hold(127, 127, 0.5f);
        CHECK(Near(run.orbit.elevation, top, 1e-5f) && run.orbit.yaw == turned);
      }
      CHECK(run.relatches == 0);
    }
  }
}

// Zooming while the stick turns is followed, and turning alone leaves the distance where it is.
void TestGarageZoomWhileTurning() {
  for (const float fps : {30.0f, 60.0f, 144.0f}) {
    GarageRun run;
    run.dt = 1.0f / fps;
    run.Hold(127, 127, 0.5f);
    const float far_radius = run.orbit.radius, per_frame = 4.0f / fps;
    for (const uint8_t rx : {uint8_t(255), uint8_t(0)}) run.Hold(rx, 0, 1.0f);
    run.Hold(127, 127, 0.5f);
    CHECK(Near(run.orbit.radius, far_radius, 0.01f));  // turning alone
    for (const uint8_t rx : {uint8_t(255), uint8_t(0)}) {
      run.ZoomHeld(3.2f, per_frame, rx, 127);
      run.Hold(127, 127, 0.5f);
      CHECK(Near(run.orbit.radius, far_radius - 3.2f, 0.1f));
      run.ZoomHeld(6.4f, per_frame, rx, 127);
      run.Hold(127, 127, 0.5f);
      CHECK(Near(run.orbit.radius, far_radius, 0.1f));
      // The reported review sequence: in at rest, out while turning, in again at rest.
      for (int round = 0; round < 3; ++round) {
        run.Zoom(3.2f, per_frame);
        CHECK(Near(run.orbit.radius, far_radius - 3.2f, 0.1f));
        run.ZoomHeld(6.4f, per_frame, rx, 0);
        run.Hold(127, 127, 0.5f);
        CHECK(Near(run.orbit.radius, far_radius, 0.1f));
      }
    }
    // Any mix, a few thousand ticks.
    uint32_t seed = 12345 + uint32_t(fps);
    const auto next = [&seed] { return seed = seed * 1103515245u + 12345u; };
    for (int step = 0; step < 4000;) {
      const uint8_t rx = uint8_t((next() >> 16) % 3 == 0 ? 127 : (next() >> 16) % 2 ? 255 : 0);
      const uint8_t ry = uint8_t((next() >> 16) % 3 == 0 ? 0 : (next() >> 16) % 2 ? 255 : 127);
      const int ticks = 1 + int((next() >> 16) % 30);
      run.zoom_held = (next() >> 16) % 2;
      const float toward = (next() >> 16) % 2 ? 3.2f : 6.4f;
      for (int i = 0; i < ticks; ++i, ++step) {
        if (run.zoom_held)
          run.dist = toward < run.dist ? std::max(toward, run.dist - per_frame) : std::min(toward, run.dist + per_frame);
        run.Tick(rx, ry);
        CHECK(run.orbit.radius >= kGarageMinRadius);
      }
    }
    run.zoom_held = false;
    run.Hold(127, 127, 0.5f);
    run.Zoom(3.2f, per_frame);
    CHECK(Near(run.orbit.radius, far_radius - 3.2f, 0.35f));
    run.Zoom(6.4f, per_frame);
    CHECK(Near(run.orbit.radius, far_radius, 0.35f));
    CHECK(run.relatches == 0);
  }
}

// A light push of the stick, at every position it can rest in and at several frame rates. Here the game's camera follows the game's own rule
// (sub_826B4070), not ours: a dead zone of 0.25 and a step of 0.04 a frame at full. Whatever it turns for must count as the stick being used,
// or its turn is taken for a new framing and the view jumps to the game's camera and back.
void TestGarageLightPush() {
  const auto game_axis = [](uint8_t byte) {
    const float v = std::clamp((float(byte) - 127.5f) * 0.0078740157f, -1.0f, 1.0f);
    return std::fabs(v) > 0.25f ? std::copysign((std::fabs(v) - 0.25f) / 0.75f, v) : 0.0f;
  };
  int differ = 0;
  for (int b = 0; b < 256; ++b) differ += (GarageAxis(uint8_t(b)) != 0.0f) != (game_axis(uint8_t(b)) != 0.0f);
  CHECK(differ == 0);
  const V3 pivot{0.0f, 0.8f, 0.0f}, origin{0.0f, 0.0f, 0.0f}, up{0.0f, 1.0f, 0.0f}, target{1.2f, 0.3f, 0.8f};
  int relatches = 0;
  float worst_step = 0.0f, worst_radius = 0.0f;
  for (const float fps : {30.0f, 60.0f, 158.0f}) {
    for (int rx = 0; rx < 256; rx += 1) {
      for (const int ry : {128, rx, 255 - rx}) {
        GarageOrbit g;
        float yaw = 0.40f, elevation = 0.10f;
        const float dt = 1.0f / fps;
        LatchGarageOrbit(g, pivot, 0.0f, GameCam(target, 6.4f, yaw, elevation));
        const float radius = g.radius;
        V3 last = GaragePose(g).pos;
        for (int i = 0; i < int(fps * 2.0f); ++i) {
          yaw += game_axis(uint8_t(rx)) * 0.04f;
          elevation = std::clamp(elevation - game_axis(uint8_t(ry)) * 0.04f, 0.05f, 0.85f);
          const GarageRaw raw = GameCam(target, 6.4f, yaw, elevation);
          const bool idle = !GarageAxis(uint8_t(rx)) && !GarageAxis(uint8_t(ry));
          if (GarageNeedsRelatch(g, 7, origin, up, 7, origin, up, GarageRawForRelatch(g, idle, raw))) {
            ++relatches;
            LatchGarageOrbit(g, pivot, 0.0f, raw);
          }
          GarageObserveRaw(g, raw, !idle, dt);
          GarageTrackRadius(g, raw, !idle);
          StepGarageOrbit(g, uint8_t(rx), uint8_t(ry), dt);
          const V3 pos = GaragePose(g).pos;
          // The furthest both axes at full can carry the camera in one frame.
          worst_step = std::max(worst_step, Len(Sub(pos, last)) / (g.radius * 3.66f * 1.4143f * dt));
          worst_radius = std::max(worst_radius, std::fabs(g.radius - radius));
          last = pos;
        }
      }
    }
  }
  std::printf("garage, light push: %d positions read differently, %d re-latches, worst step %.2f of the limit, radius off by %.3f\n", differ,
              relatches, worst_step, worst_radius);
  CHECK(relatches == 0);
  CHECK(worst_step <= 1.001f);
  CHECK(worst_radius < 0.001f);
}

void TestGaragePivotBounds() {
  CHECK(GaragePivotLocalValid({0.0f, 0.808f, 0.0f}));
  CHECK(GaragePivotLocalValid({1.49f, 0.21f, -1.49f}));
  CHECK(GaragePivotLocalValid({-1.49f, 1.99f, 1.49f}));
  CHECK(!GaragePivotLocalValid({0.0f, 0.2f, 0.0f}));
  CHECK(!GaragePivotLocalValid({0.0f, 2.0f, 0.0f}));
  CHECK(!GaragePivotLocalValid({0.0f, 0.0f, 0.0f}));
  CHECK(!GaragePivotLocalValid({1.5f, 0.8f, 0.0f}));
  CHECK(!GaragePivotLocalValid({0.0f, 0.8f, -1.5f}));
  CHECK(!GaragePivotLocalValid({NAN, 0.8f, 0.0f}));
}

void TestGarageFloorClamp() {
  GarageOrbit g;
  const V3 pivot{0.0f, 0.8f, 0.0f};
  const float floor = 0.0f;
  CHECK(LatchGarageOrbit(g, pivot, floor, {{0.0f, 0.645f + 6.4f * std::sin(0.004f), -6.4f * std::cos(0.004f)}, {0.0f, 0.0f, -1.0f}}));
  for (int i = 0; i < 400; ++i) {
    StepGarageOrbit(g, 127, 255, 1.0f / 60.0f);
    const AimedPose pose = GaragePose(g);
    CHECK(pose.pos.y >= floor + 0.15f - 1.0e-4f);
    CHECK(Near(Len(Sub(pivot, pose.pos)), g.radius, 1.0e-3f));
    const V3 delta = Sub(pivot, pose.pos);
    CHECK(std::fabs(Dot(delta, pose.right)) < 1.0e-3f && std::fabs(Dot(delta, pose.up)) < 1.0e-3f);
  }
  CHECK(Near(g.elevation, g.base_elevation, 1.0e-5f));
  const AimedPose bottom = GaragePose(g);
  const AimedPose half = AimedOrbit(pivot, g.radius, g.base_angle + kPi, g.elevation);
  CHECK(half.pos.y >= floor + 0.15f - 1.0e-4f);
  CHECK(std::fabs(Dot(Sub(pivot, half.pos), half.right)) < 1.0e-3f);
  CHECK(std::fabs(Dot(Sub(pivot, half.pos), half.up)) < 1.0e-3f);
}

void TestPlayerAdjust() {
  using namespace larecomp::camorbit;
  const V3 pivot{0.0f, 0.7f, 0.0f};
  V3 pos{0.0f, 1.5f, -10.0f}, look{0.0f, 1.0f, 2.0f};
  Check(!ApplyChaseAdjust(pos, look, pivot, ChaseAdjust{}) && pos.z == -10.0f, "chase: neutral leaves the camera", __LINE__);
  Check(ApplyChaseAdjust(pos, look, pivot, {1.5f, 0.5f, 0.25f}), "chase: applied", __LINE__);
  Check(std::fabs(pos.z + 15.0f) < 1e-4f && std::fabs(pos.y - 2.0f) < 1e-4f && std::fabs(look.y - 1.25f) < 1e-4f,
        "chase: flat distance, height and aim", __LINE__);

  V3 eye{0.0f, 1.0f, 0.0f}, target{0.0f, 1.0f, 5.0f};
  Check(!ApplyCockpitAdjust(eye, target, CockpitAdjust{}), "cockpit: neutral leaves the view", __LINE__);
  Check(ApplyCockpitAdjust(eye, target, {0.1f, 0.2f, 0.3f, 0.0f}), "cockpit: applied", __LINE__);
  // Facing +z with Y up, the right-hand side is -x.
  Check(std::fabs(eye.x + 0.3f) < 1e-4f && std::fabs(eye.y - 1.1f) < 1e-4f && std::fabs(eye.z - 0.2f) < 1e-4f,
        "cockpit: up, forward and right", __LINE__);
  Check(std::fabs(target.z - eye.z - 5.0f) < 1e-4f && std::fabs(target.y - eye.y) < 1e-4f, "cockpit: the view direction stands", __LINE__);
  ApplyCockpitAdjust(eye, target, {0.0f, 0.0f, 0.0f, 0.1f});
  Check(target.y > eye.y, "cockpit: positive tilt looks up", __LINE__);
  eye = {0.0f, 1.0f, 0.0f};
  target = {0.0f, 1.0f, 5.0f};
  ApplyCockpitAdjust(eye, target, {-0.2f, 0.0f, 0.0f, 0.0f});
  Check(std::fabs(eye.y - 1.0f) < 1e-4f && std::fabs(target.y - eye.y) < 1e-4f, "cockpit: a height below the floor counts as the floor", __LINE__);
}

// The camera view decides, not the length of the arm: a chase view pulled close still orbits the car.
void TestShortBoomRig() {
  using namespace larecomp::camorbit;
  Params p;
  In in;
  in.pivot = {0.0f, 0.645f, 0.0f};
  in.pos = {0.0f, 1.6f, 1.5f};  // 1.5 m flat, inside inplace_dist
  in.look = {0.0f, 1.0f, -3.0f};
  for (int rig : {2, 3, 4}) {
    in.rig = rig;
    Check(Classify(in, p) == Mode::Orbit, "short chase boom orbits", __LINE__);
    const Out o = Apply(in, 3.14159265f, 0.0f, p);
    Check(std::fabs(o.pos.z + 1.5f) < 1e-3f && std::fabs(o.look.z - 3.0f) < 1e-3f, "short chase boom: in front, facing the car", __LINE__);
    float raise = 0.0f, lower = 0.0f;
    PitchRoom(in, p, 0.7f, raise, lower);
    Check(raise == 0.7f && lower > 0.6f && lower < 0.7f, "short chase boom: room from the elevation", __LINE__);
  }
  for (int rig : {0, 1}) {
    in.rig = rig;
    Check(Classify(in, p) == Mode::InPlace, "bumper and cockpit turn in place", __LINE__);
  }
  in.rig = -1;
  Check(Classify(in, p) == Mode::InPlace, "unknown view goes by the distance", __LINE__);
}

void TestFovScale() {
  using namespace larecomp::camorbit;
  const uint32_t boom = 0x82044DB4, track = 0x820449DC, unknown = 0;
  // Every state but the orbit cameras takes the setting of the camera's number: driving, the track cameras, photo mode, one not read.
  for (uint32_t state : {boom, track, 0x82044B74u, 0x820441C4u, unknown}) {
    const CameraStateFacts facts{state};
    Check(FovScaleForCamera(1, facts, 1.2, 1.5) == 1.2, "fov: cockpit takes the cockpit scale", __LINE__);
    for (int chase : {2, 3, 4}) Check(FovScaleForCamera(chase, facts, 1.2, 1.5) == 1.5, "fov: chase views take the chase scale", __LINE__);
    for (int other : {-1, 0, 5, 6})
      Check(FovScaleForCamera(other, facts, 1.2, 1.5) == 1.0, "fov: bumper, cutscene and menus keep the game's", __LINE__);
  }
  for (uint32_t state : {kCamStatePolar, kCamStatePolarCollide, kCamStateMcPolar})
    for (int camera : {0, 1, 2, 3, 4, 5, 6})
      Check(FovScaleForCamera(camera, {state}, 2.0, 2.0) == 1.0, "fov: the orbit cameras keep the game's", __LINE__);
}

// A move between states: the game's field is from + (to - from) * weight, and the drawn field must start and end on what the two
// states draw by themselves, with no step in between. Leaving the garage, entering it, and moves between two states of a kind.
void TestFovStateBlend() {
  using namespace larecomp::camorbit;
  const uint32_t boom = 0x82044DB4;
  struct Move {
    uint32_t from, to;
    double from_fov, to_fov;
  };
  const Move moves[] = {{kCamStatePolar, boom, 37.5, 25.0}, {boom, kCamStatePolar, 25.0, 37.5},
                        {boom, boom, 25.0, 35.0},           {kCamStatePolar, kCamStateMcPolar, 37.5, 30.0}};
  for (const Move& m : moves)
    for (double scale : {0.7, 1.0, 1.6, 2.0}) {
      const double first = m.from_fov * FovScaleForCamera(3, {m.from}, 1.0, scale);
      const double final = m.to_fov * FovScaleForCamera(3, {m.to}, 1.0, scale);
      constexpr int kFrames = 48;  // 0.8 s at 60 frames a second
      double last = first;
      for (int i = 0; i <= kFrames; ++i) {
        const float weight = static_cast<float>(i) / kFrames;
        const double game = m.from_fov + (m.to_fov - m.from_fov) * weight;
        const double out = game * FovScaleForCamera(3, {kCamStateBlend, m.from, m.to, weight}, 1.0, scale);
        if (i == 0) Check(std::fabs(out - first) < 1e-9, "fov move: starts on the first state's field", __LINE__);
        if (i == kFrames / 2 && m.from == boom && m.to == boom)
          Check(std::fabs(out - (first + final) / 2) < 1e-9, "fov move: between driving views the set angle all the way", __LINE__);
        // The two factors move at once, so a frame may step somewhat more than an even share, never a multiple of it.
        Check(std::fabs(out - last) <= (std::fabs(final - first) + std::fabs(m.to_fov - m.from_fov) * std::fabs(scale - 1.0)) * 2.0 / kFrames + 1e-9,
              "fov move: no jump", __LINE__);
        last = out;
      }
      Check(std::fabs(last - final) < 1e-9, "fov move: ends on the second state's field", __LINE__);
    }
  const CameraStateFacts half{kCamStateBlend, kCamStatePolar, boom, 0.5f};
  Check(FovScaleForCamera(3, half, 1.0, 2.0) == 1.5, "fov move: halfway between the two scales", __LINE__);
  Check(FovScaleForCamera(3, {kCamStateBlend, kCamStatePolar, boom, -1.0f}, 1.0, 2.0) == 1.0, "fov move: weight below 0", __LINE__);
  Check(FovScaleForCamera(3, {kCamStateBlend, kCamStatePolar, boom, 2.0f}, 1.0, 2.0) == 2.0, "fov move: weight above 1", __LINE__);
}

// The pause screen: the game blends the field of view from the driving angle to the shot's. The scale follows that blend, so no frame
// may step further than the two ends of the blend do between the same weights.
void TestFovPauseBlend() {
  using larecomp::camorbit::FovForView;
  const float driving = 40.0f, shot = 25.0f;
  for (int frames : {38, 91}) {  // the blend's length at 60 and at 144 frames a second
    for (double scale : {0.7, 1.0, 1.2, 1.6}) {
      for (bool closing : {false, true}) {
        double last = 0.0;
        for (int i = 0; i <= frames + 4; ++i) {
          const int step = std::clamp(i - 2, 0, frames);
          const float weight = static_cast<float>(closing ? frames - step : step) / static_cast<float>(frames);
          const float game = driving + (shot - driving) * weight;
          const double out = FovForView(game, scale, weight, shot);
          if (scale == 1.0) Check(out == static_cast<double>(game), "fov blend: at 1.0 the game's value, bit for bit", __LINE__);
          if (weight == 0.0f) Check(out == driving * scale, "fov blend: the driving view has the set angle", __LINE__);
          if (weight == 1.0f) Check(out == shot, "fov blend: the pause shot has the game's angle", __LINE__);
          const double own_step = std::fabs(shot - driving * scale) / frames;
          if (i) Check(std::fabs(out - last) <= own_step + 1e-4, "fov blend: no step beyond the blend's own", __LINE__);
          last = out;
        }
      }
    }
  }
  // Where the game has no shot (driving, and a pause that leaves the driving camera in view) the set angle stays.
  Check(FovForView(driving, 1.6, 0.0, shot) == driving * 1.6, "fov blend: no shot keeps the set angle", __LINE__);
}

void TestLegacyGate() {
  BoomLegacyGate gate;
  gate.BoomFrame(); CHECK(!gate.MatrixMayApply());  // active boom frame, zero mouse angle too
  CHECK(gate.MatrixMayApply());
  gate.BoomFrame(); gate.BoomFrame();
  CHECK(!gate.MatrixMayApply());
  CHECK(gate.MatrixMayApply());
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Replay of a recording (cam_orbit_record): one row per camBoomCS update with the look engaged.
//   t,yaw,pitch,flag668,px,py,pz,lx,ly,lz,cx,cy,cz
// ---------------------------------------------------------------------------------------------------------------------------------------
int Replay(const char* path) {
  std::ifstream f(path);
  if (!f) {
    std::printf("cannot open %s\n", path);
    return 2;
  }
  Params p;
  std::string line;
  int rows = 0, bad = 0;
  int per_mode[4] = {0, 0, 0, 0};
  double old_miss_sum = 0.0, old_miss_max = 0.0;
  int old_n = 0;
  float worst_dist = 0.0f, worst_half = 0.0f;
  while (std::getline(f, line)) {
    if (line.empty() || line[0] == 't' || line[0] == '#') continue;
    for (char& c : line)
      if (c == ',') c = ' ';
    std::istringstream s(line);
    double t;
    float yaw, pitch;
    int flag;
    In in;
    if (!(s >> t >> yaw >> pitch >> flag >> in.pos.x >> in.pos.y >> in.pos.z >> in.look.x >> in.look.y >> in.look.z >> in.pivot.x >> in.pivot.y >> in.pivot.z)) {
      ++bad;
      continue;
    }
    in.mounted_flag = flag != 0;
    ++rows;
    Out o = Apply(in, yaw, pitch, p);
    ++per_mode[int(o.mode)];
    if (o.mode == Mode::Orbit) {
      // The rules, on a real frame: distance to the car's middle kept, half a turn goes through it.
      const float dd = std::fabs(Len(Sub(o.pos, in.pivot)) - Len(Sub(in.pos, in.pivot)));
      if (dd > worst_dist) worst_dist = dd;
      Out half = Apply(in, kPi, 0.0f, p);
      const float hm = HDist(Scale(Add(in.pos, half.pos), 0.5f), in.pivot);
      if (hm > worst_half) worst_half = hm;
      const double miss = HDist(OldOrbitCentre(in.pos, in.look, 7.5f), in.pivot);
      old_miss_sum += miss;
      if (miss > old_miss_max) old_miss_max = miss;
      ++old_n;
    } else if (o.mode == Mode::InPlace) {
      if (std::memcmp(&o.pos, &in.pos, sizeof(V3)) != 0) {
        std::printf("FAILED replay t=%.3f: an in-place camera moved\n", t);
        ++g_failed;
      }
    }
  }
  std::printf("replay %s: %d frames (%d unreadable) orbit %d, in-place %d, orbit-lookat %d, skipped %d\n", path, rows, bad, per_mode[0], per_mode[1],
              per_mode[2], per_mode[3]);
  std::printf("  new: distance to the car's middle off by at most %.4f, half turn misses the middle by at most %.4f\n", worst_dist, worst_half);
  if (old_n)
    std::printf("  old: its centre sat %.2f from the car's middle on average, %.2f at worst\n", old_miss_sum / old_n, old_miss_max);
  ++g_checks;
  if (worst_dist > 0.01f || worst_half > 0.01f) {
    ++g_failed;
    std::printf("FAILED replay: the orbit drifted off the car's middle\n");
  }
  if (rows == 0) {
    ++g_failed;
    std::printf("FAILED replay: no frames in %s\n", path);
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  TestIdentity();
  TestHalfTurnThroughTheMiddle();
  TestYawKeepsDistance();
  TestYawSign();
  TestPitch();
  TestInPlace();
  TestPivotFallback();
  TestDrivingSteadyLook();
  TestOldCentreMissed();
  TestGarageOrbitAimsAtTheMiddle();
  TestGarageStep();
  TestGarageRelatch();
  TestGarageZoom();
  TestGarageZoomWhileTurning();
  TestGarageLightPush();
  TestGaragePivotBounds();
  TestGarageFloorClamp();
  TestGarageHeight();
  TestLegacyGate();
  TestPlayerAdjust();
  TestShortBoomRig();
  TestFovScale();
  TestFovStateBlend();
  TestFovPauseBlend();
  for (int i = 1; i < argc; ++i) {
    const int r = Replay(argv[i]);
    if (r != 0) return r;
  }
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
