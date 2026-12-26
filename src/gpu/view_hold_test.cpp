#include "view_hold_rules.h"
#include "env_hold_link.h"
#include "side_view_ui_map.h"

#include <cstdio>
#include <limits>
#include <numbers>

namespace {
using namespace mcla::gpu::view_hold;
using mcla::gpu::env_hold::Resolution;

int checks = 0;
int failures = 0;

void Check(bool condition, const char* message) {
  ++checks;
  if (!condition) {
    std::printf("FAIL: %s\n", message);
    ++failures;
  }
}

Vec3 Yaw(float degrees) {
  const float angle = degrees * std::numbers::pi_v<float> / 180.0f;
  return {std::sin(angle), 0.0f, std::cos(angle)};
}

void RefreshRules() {
  const Sample capture{.camera = {{0, 0, 0}, {0, 0, 1}, {0, 1, 0}},
                       .time_ns = 100'000'000, .brightness = 0.4f};
  const Limits limits;
  Sample now = capture;
  Check(Decide(limits, capture, now, false) == Decision::kMissing, "wait for both resolved products");
  now.time_ns = 60'000'000'000;
  Check(Decide(limits, capture, now, true) == Decision::kAge, "parked in a live world: the traffic in the paint goes on");
  now.frozen = true;
  Check(Decide(limits, capture, now, true) == Decision::kHold, "a paused world has no periodic redraw");
  now.camera.position[0] = 0.049f;
  now.camera.forward = Yaw(0.49f);
  Check(Decide(limits, capture, now, true) == Decision::kHold, "paused jitter stays inside the deadbands");
  now.camera.position[0] = 0.051f;
  Check(Decide(limits, capture, now, true) == Decision::kAge, "slow travel still refreshes");
  now.camera.position[0] = 0;
  now.camera.forward = Yaw(0.51f);
  Check(Decide(limits, capture, now, true) == Decision::kAge, "small sustained turns still refresh");
  now.camera.forward = capture.camera.forward;
  now.camera.up = {0.01f, 0.99995f, 0.0f};
  Check(Decide(limits, capture, now, true) == Decision::kAge, "slow camera roll still refreshes");

  now = capture;
  now.time_ns = 133'000'000;
  now.camera.position = {8.0f, 0, 0};
  now.camera.forward = Yaw(19.99f);
  Check(Decide(limits, capture, now, true) == Decision::kHold, "within all moving limits");
  now.time_ns = 135'000'000;
  Check(Decide(limits, capture, now, true) == Decision::kAge, "never older than a console frame");
  now.time_ns = 101'000'000;
  now.camera.position[0] = 8.01f;
  Check(Decide(limits, capture, now, true) == Decision::kTravel, "8 m travel forces a refresh");
  now.camera.position[0] = 0;
  now.camera.forward = Yaw(20.01f);
  Check(Decide(limits, capture, now, true) == Decision::kTurn, "20 degree yaw forces a refresh");
  now.camera.forward = capture.camera.forward;
  now.camera.up = {0.35f, 0.93675f, 0.0f};
  Check(Decide(limits, capture, now, true) == Decision::kTurn, "roll has the same limit");

  now = capture;
  now.cut = true;
  Check(Decide(limits, capture, now, true) == Decision::kCut, "cut at identical pose refreshes");
  now.cut = false;
  now.time_ns--;
  Check(Decide(limits, capture, now, true) == Decision::kCut, "clock regression refreshes");
  now = capture;
  for (uint32_t world : {1u, 2u, 4u, 8u, 16u}) {
    now.world = world;
    Check(Decide(limits, capture, now, true) == Decision::kWorld, "world or source changes refresh");
    Check(Decide(limits, now, capture, true) == Decision::kWorld, "returning to the previous world refreshes");
  }
  now = capture;
  ++now.clock_jumps;
  Check(Decide(limits, capture, now, true) == Decision::kLight, "hour jump");
  now = capture;
  now.weather = 2;
  Check(Decide(limits, capture, now, true) == Decision::kLight, "weather change");
  now = capture;
  now.brightness = 0.263f;
  Check(Decide(limits, capture, now, true) == Decision::kLight, "enter a darker tunnel");
  Check(Decide(limits, now, capture, true) == Decision::kLight, "leave a darker tunnel");
  now.brightness = 0.264f;
  Check(Decide(limits, capture, now, true) == Decision::kHold, "small brightness variation");
  now.brightness = -1;
  Check(Decide(limits, capture, now, true) == Decision::kHold, "missing lighting sample preserves the product");
  now.camera.position[0] = std::numeric_limits<float>::quiet_NaN();
  Check(Decide(limits, capture, now, true) == Decision::kMissing, "invalid current camera fails open");
  Check(Decide(limits, now, capture, true) == Decision::kMissing, "invalid captured camera fails open");
}

void SceneRefreshRules() {
  using namespace mcla::gpu::env_hold;
  SceneRefresh refresh;
  unsigned resets = 0;
  const auto histories = [&] {
    ++resets;
    return kCarReflection | kSsr;
  };
  Check(!refresh.Pending(refresh.Current()), "normal play has no scene refresh pending");
  refresh.Complete(0, histories);
  const auto load = refresh.Request();
  const auto settled = refresh.Request();
  refresh.Complete(load, histories);
  Check(resets == 0 && refresh.Pending(settled), "an unrequested or stale redraw does not reset the histories");
  refresh.Complete(settled, histories);
  refresh.Complete(settled, histories);
  Check(!refresh.Pending(settled), "a resolved draw of the settled scene permits holding again");
  Check(resets == 1 && refresh.Resets(settled) == (kEnvironment | kCarReflection | kSsr) &&
        refresh.Resets(load) == 0, "the resolved epoch attests its history resets exactly once");
  const auto timed_out = refresh.Request();
  refresh.Abandon(timed_out);
  refresh.Complete(timed_out, histories);
  Check(resets == 1 && !refresh.Pending(timed_out) && !refresh.Resets(timed_out),
        "an abandoned epoch neither keeps forcing draws nor attests a reset");
  Check(refresh.Pending(refresh.Request()), "abandoning a draw does not cancel the next scene");
}

void MovingAndSettling() {
  Limits limits;
  Sample capture{.camera = {{0, 0, 0}, {0, 0, 1}, {0, 1, 0}}};
  // Frames between redraws in steady motion, with a jitter of 0.4 ms.
  const auto check_period = [](const Limits& rule, uint64_t fps, uint64_t want, const char* message, float speed = 0.12f) {
    Sample drawn{.camera = {{0, 0, 0}, {0, 0, 1}, {0, 1, 0}}};
    uint64_t before = 0, last = 0;
    bool even = true;
    for (uint64_t frame = 1; frame <= 120; ++frame) {
      Sample now = drawn;
      now.time_ns = frame * 1'000'000'000 / fps + (frame % 2) * 400'000;
      now.frame_ns = now.time_ns - before;
      before = now.time_ns;
      now.camera.position[0] = speed * float(frame);
      if (Decide(rule, drawn, now, true) != Decision::kHold) {
        if (last) even &= frame - last == want;
        last = frame;
        drawn = now;
      }
    }
    Check(last && even, message);
  };
  check_period(EnvLimits(true), 30, 1, "low class at 30: every frame");
  check_period(EnvLimits(true), 40, 1, "low class at 40: every frame, not 20 Hz");
  check_period(EnvLimits(true), 50, 1, "low class at 50: every frame, not 25 Hz");
  check_period(EnvLimits(true), 60, 2, "low class at 60: every second frame");
  check_period(EnvLimits(true), 90, 3, "low class at 90: every third frame");
  check_period(EnvLimits(true), 120, 4, "low class at 120: every fourth frame");
  check_period(EnvLimits(true), 144, 4, "low class at 144: at least 30 Hz");
  for (uint64_t fps : {30, 60, 120, 240}) {
    check_period(EnvLimits(false), fps, 1, "every frame while the view moves");
  }
  Sample now = capture;
  now.time_ns = 60'000'000'000;
  now.frame_ns = 16'666'667;
  now.frozen = true;
  Check(Decide(EnvLimits(false), capture, now, true) == Decision::kHold, "a still view of a frozen world holds on every class");
  for (const bool low : {false, true}) {
    check_period(EnvLimits(low), 30, 1, "still at 30: every frame", 0.0f);
    check_period(EnvLimits(low), 60, 2, "still at 60: every second frame", 0.0f);
    check_period(EnvLimits(low), 144, 4, "still at 144: at least 30 Hz", 0.0f);
  }
  now = capture;
  now.camera.position[0] += 8.1f;
  Check(Decide(limits, capture, now, true) == Decision::kTravel, "crossing the travel threshold refreshes");
  capture = now;
  now.time_ns += 90'000'000;
  now.frozen = true;
  now.camera.position[0] -= 0.02f;
  Check(Decide(limits, capture, now, true) == Decision::kHold, "settling around the old threshold does not oscillate");
}

void MapRefreshRules() {
  const MapSample capture{.car = {{0, 0, 0}, {0, 0, 1}, {0, 1, 0}},
                          .zoom = {1, 1, 1}, .owner = 1, .has_transform = true};
  constexpr int64_t deadline = 33'333'333;
  const auto check = [&](const MapSample& now, Decision want, const char* message) {
    Check(DecideMap(capture, now, deadline, true) == want, message);
  };
  Check(DecideMap(capture, capture, deadline, false) == Decision::kMissing,
        "missing or incompatible resolve replays the radar draws");
  MapSample now = capture;
  now.time_ns = deadline - 1;
  check(now, Decision::kHold, "parked holds until 30 Hz");
  ++now.time_ns;
  check(now, Decision::kAge, "parked redraws moving markers at 30 Hz");
  now.time_ns = 1;
  now.car.position[0] = 2.0f;
  now.car.forward = Yaw(2.99f);
  check(now, Decision::kHold, "small travel and steering stay held before the deadline");
  now.car.position[0] = 2.01f;
  check(now, Decision::kTravel, "fast travel forces an immediate update");
  now.car.position[0] = 0.0f;
  now.car.forward = Yaw(3.01f);
  check(now, Decision::kTurn, "heading forces an immediate update");
  now = capture;
  now.angles[1] = 0.053f;
  check(now, Decision::kTurn, "movie rotation can change on its own");
  now.angles[1] = 2.0f * std::numbers::pi_v<float> - 0.015f;
  check(now, Decision::kHold, "a heading wrapping around north stays held");
  now.origin[2] += 2.01f;
  check(now, Decision::kTravel, "the movie can pan while the car stands still");
  now = capture;
  now.zoom[2] += 0.00005f;
  check(now, Decision::kHold, "ignore zoom noise");
  now.zoom[2] += 0.001f;
  check(now, Decision::kWorld, "zoom refreshes immediately");
  now = capture;
  now.has_transform = false;
  check(now, Decision::kWorld, "the map's transform availability changed");
  now = capture;
  now.zoom[0] = std::numeric_limits<float>::quiet_NaN();
  check(now, Decision::kMissing, "invalid projection redraws the view");
  Check(DecideMap(now, capture, deadline, true) == Decision::kMissing,
        "a missing old projection redraws even if the new one is valid");
  now = capture;
  now.car.forward = {0, 1, 0};
  now.car.up = {0, 0, -1};
  check(now, Decision::kMissing, "no heading in the map plane");
  now = capture;
  now.owner++;
  check(now, Decision::kWorld, "a replacement movie cannot reuse the product");
  now = capture;
  now.world = 1;
  check(now, Decision::kWorld, "a pause or photo transition refreshes");
  now = capture;
  now.cut = true;
  check(now, Decision::kCut, "scripted cut refreshes");
  now = capture;
  now.clock_epoch++;
  check(now, Decision::kCut, "scene clock epoch change refreshes");
  now.time_ns = 10;
  Check(DecideMap(now, capture, deadline, true) == Decision::kCut, "clock regression refreshes");

  for (int64_t fps : {24, 30, 40, 60, 90, 120, 144}) {
    now = capture;
    MapSample last = now;
    int64_t due = MapDeadline(now, 0, Decision::kMissing);
    int captures = 0;
    for (int64_t frame = 1; frame <= fps; ++frame) {
      now.time_ns = frame * 1'000'000'000 / fps;
      const auto decision = DecideMap(last, now, due, true);
      if (decision != Decision::kHold) {
        last = now;
        due = MapDeadline(now, due, decision);
        ++captures;
      }
    }
    Check(captures == std::min<int64_t>(fps, 30), "30 Hz on even and uneven frame rates");
  }
  now.time_ns = 1'000'000'000;
  Check(MapDeadline(now, deadline, Decision::kAge) == now.time_ns + deadline,
        "no catch-up burst after a hitch");
  Check(MapDeadline(now, deadline, Decision::kTurn) == now.time_ns + deadline,
        "a forced draw restarts cadence");
}

void RadarIdentity() {
  using mcla::gpu::ui_map_views::RadarTarget;
  struct Key {
    uint16_t base_tiles = 168, pitch = 240;
    uint8_t depth = 0, format = 0, samples = 4, reserved = 0;
  };
  constexpr uint32_t size = (219u << 18) | (219u << 3);
  Check(RadarTarget(Key{}, size), "the 220x220 radar alone is eligible");
  Check(!RadarTarget(Key{}, 0), "a missing declaration fails open");
  Check(!RadarTarget(Key{}, size + 8), "foreign use of the radar key fails open");
  Check(!RadarTarget(Key{.base_tiles = 169}, size), "a different EDRAM tile fails open");
  Check(!RadarTarget(Key{.pitch = 238}, size), "a different framebuffer pitch fails open");
  Check(!RadarTarget(Key{.base_tiles = 0, .pitch = 760}, size), "expanded map stays live");
  Check(!RadarTarget(Key{.base_tiles = 224, .pitch = 160}, size), "impostor refresh stays live");
  Check(!RadarTarget(Key{.base_tiles = 224, .pitch = 280}, size), "256x256 refresh stays live");
  Check(!RadarTarget(Key{.depth = 1}, size), "depth cannot share the radar hold");
  Check(!RadarTarget(Key{.format = 1}, size), "a different color format fails open");
  Check(!RadarTarget(Key{.samples = 2}, size), "a different sample count fails open");
  Check(!RadarTarget(Key{.reserved = 1}, size), "a different EDRAM layer fails open");
}
}  // namespace

int main() {
  RefreshRules();
  SceneRefreshRules();
  MovingAndSettling();
  MapRefreshRules();
  RadarIdentity();
  Check(Resolution("game") == "off" && Resolution("off") == "off", "keep the guest resolution preference");
  for (const auto value : {"auto", "high", "ultra", "on"}) {
    Check(Resolution(value) == "on", "higher and Auto resolutions migrate to the fixed 2x mode");
  }
  std::printf("view hold: %d checks, %d failures\n", checks, failures);
  return failures != 0;
}
