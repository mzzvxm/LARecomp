#include "frame_pacing_rules.h"
#include "replay_pace.h"
#include "gpu/gpu.h"
#include "gpu/present_schedule.h"
#include "gpu/present_rules.h"
#include "gpu/display_refresh_rules.h"

#include <algorithm>
#include <cstdio>
#include <deque>
#include <map>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
namespace rules = mc::pacing::rules;
using namespace mcla::gpu;

constexpr int64_t kTicksPerMs = 10'000;
constexpr int64_t kFrequency = 1000 * kTicksPerMs;
constexpr int64_t kSubmitTail = kTicksPerMs / 2;

bool TestMissingPresents() {
  for (bool vsync : {false, true}) {
    for (bool generating : {false, true}) {
      rules::Plan plan;
      PresentPacingAvailability availability;
      int64_t now = 100 * kTicksPerMs;
      int player_cap = 60;
      constexpr int generation_cap = 40;
      for (int frame = 0; frame < 420; ++frame) {
        const bool presenting = frame < 60 || frame >= 360;
        const auto when = PresentPacingAvailability::Clock::time_point{} + std::chrono::milliseconds(frame);
        availability.Record(true, presenting ? PresentPacingAvailability::Event::kPresented
                                            : PresentPacingAvailability::Event::kNoSurface, when);
        // An idle overlay present must not change ownership of guest pacing.
        availability.Record(false, presenting ? PresentPacingAvailability::Event::kNoSurface
                                             : PresentPacingAvailability::Event::kPresented, when);
        if (availability.Presenting() != presenting) return false;
        if (frame == 180) player_cap = 30;
        const int cap = generating ? generation_cap : player_cap;
        const int64_t period = kFrequency / cap;
        const bool scheduled = rules::Wanted(true, true, false,
            CanSchedulePresents(true, generating, false, false, false, availability.Presenting()), false);
        if (scheduled) {
          rules::Update(plan, now, kTicksPerMs, [] {}, [period] { return period; },
                        vsync ? kFrequency / 120 : 0, vsync ? kTicksPerMs : 0, vsync ? 120 : 0);
          if (!presenting) return false;
          // A healthy renderer waits for each planned present.
          if (plan.target - now > kFrequency / 10) return false;
          now = std::max(now + kTicksPerMs, plan.target);
        } else {
          // The existing limiter owns these frames and reads the current cap.
          plan = {};
          now += period;
        }
        if (frame >= 60 && frame < 360 && scheduled) return false;
        if (frame >= 360 && !generating && !scheduled) return false;
      }
      availability.Record(true, PresentPacingAvailability::Event::kNoSurface, {});
      availability.Reset();
      if (!availability.Presenting()) return false;
    }
  }
  return true;
}

bool TestTransientPresentDrop() {
  PresentPacingAvailability availability;
  using Event = PresentPacingAvailability::Event;
  const auto start = PresentPacingAvailability::Clock::time_point{};
  const auto record = [&](bool guest, Event event, int ms) {
    availability.Record(guest, event, start + std::chrono::milliseconds(ms));
  };
  record(true, Event::kPresented, 0);
  record(true, Event::kSkipped, 10);
  if (!availability.Presenting()) return false;
  record(true, Event::kPresented, 20);
  record(true, Event::kSkipped, 30);
  record(false, Event::kPresented, 140);
  record(true, Event::kSkipped, 129);
  if (!availability.Presenting()) return false;
  record(true, Event::kSkipped, 130);
  if (availability.Presenting()) return false;
  record(false, Event::kPresented, 131);
  if (availability.Presenting()) return false;
  record(true, Event::kPresented, 132);
  if (!availability.Presenting()) return false;
  record(true, Event::kNoSurface, 133);
  return !availability.Presenting();
}

bool TestPresentAttemptScope() {
  PresentPacingAvailability availability;
  {
    PresentPacingAttempt idle(availability, false);
    idle.NoSurface();
  }
  if (!availability.Presenting()) return false;
  {
    PresentPacingAttempt guest(availability, true);
    guest.Done();
  }
  if (!availability.Presenting()) return false;
  {
    PresentPacingAttempt guest(availability, true);
    guest.NoSurface();
  }
  return !availability.Presenting();
}

bool TestPresentGuardDone() {
  using Clock = PresentPacingAvailability::Clock;
  PresentPacingAvailability availability;
  { PresentPacingAttempt guest(availability, true); guest.Done(); }
  std::this_thread::sleep_until(Clock::now() + std::chrono::milliseconds(125));
  availability.Record(true, PresentPacingAvailability::Event::kSkipped, Clock::now());
  return availability.Presenting();
}

bool TestPresentGuardDefault() {
  using Clock = PresentPacingAvailability::Clock;
  PresentPacingAvailability availability;
  { PresentPacingAttempt guest(availability, true); }
  std::this_thread::sleep_until(Clock::now() + std::chrono::milliseconds(125));
  availability.Record(true, PresentPacingAvailability::Event::kSkipped, Clock::now());
  return !availability.Presenting();
}

bool TestPresentGuardReset() {
  using Clock = PresentPacingAvailability::Clock;
  PresentPacingAvailability availability;
  availability.Record(true, PresentPacingAvailability::Event::kSkipped, Clock::now());
  std::this_thread::sleep_until(Clock::now() + std::chrono::milliseconds(60));
  availability.Reset();
  std::this_thread::sleep_until(Clock::now() + std::chrono::milliseconds(70));
  availability.Record(true, PresentPacingAvailability::Event::kSkipped, Clock::now());
  return availability.Presenting();
}

bool TestAheadPlanRecovers() {
  for (bool vsync : {false, true}) {
    rules::Plan plan;
    plan.active = true;
    plan.target = 5 * kFrequency;
    plan.ideal_target = plan.target;
    plan.latency = 10 * kTicksPerMs;
    const int64_t now = kFrequency;
    const int64_t period = kFrequency / 60;
    plan.refresh_mode = vsync ? 120 : 0;
    plan.refresh_phase_known = vsync;
    rules::Update(plan, now, kTicksPerMs, [] {}, [period] { return period; },
                  vsync ? kFrequency / 120 : 0, vsync ? kTicksPerMs : 0, vsync ? 120 : 0);
    if (plan.target - now > kFrequency / 10) return false;
  }
  rules::Plan slow;
  slow.active = true;
  slow.latency = 10 * kTicksPerMs;
  const int64_t now = kFrequency;
  slow.target = now + 120 * kTicksPerMs;
  const int64_t old_target = slow.target;
  const int64_t period = 200 * kTicksPerMs;
  rules::Update(slow, now, kTicksPerMs, [] {}, [period] { return period; });
  return slow.target == old_target + period;
}

bool TestRefreshPollCache() {
  DisplayRefreshCache cache;
  int calls = 0;
  auto read = [&] { ++calls; return DisplayRefreshRate{60000, 1001}; };
  for (int second = 0; second < 100; ++second) {
    const auto rate = cache.Poll({1, 60}, read);
    if (rate.numerator != 60000 || rate.denominator != 1001) return false;
  }
  if (calls != 1) return false;
  cache.Poll({1, 59}, read);
  if (calls != 2) return false;
  cache.Poll({2, 59}, read);
  if (calls != 3) return false;
  for (int second = 0; second < 100; ++second) cache.Poll({2, 59}, read);
  if (calls != 3) return false;
  cache.Reset();
  cache.Poll({2, 59}, read);
  return calls == 4;
}

bool TestWanted() {
  using mcla::gpu::CanSchedulePresents;
  const bool normal = CanSchedulePresents(true, false, false, false, false, true);
  // The same eligibility applies to both backends, their present paths and
  // VSync modes. Standalone XeLL does not set xell_paced when the game owns it.
  for (bool d3d12 : {false, true}) {
    for (bool vsync : {false, true}) {
      for (auto topology : {PresentTopology::kSameAdapter, PresentTopology::kCrossAdapter}) {
        const PresentPolicy policy{d3d12, true, vsync, false, false, false, false, false};
        const auto path = ChoosePresentPath(topology, policy);
        if (path == PresentPath::kD3D12Xell || !rules::Wanted(true, true, false, normal, false))
          return false;
      }
    }
  }
  return rules::Wanted(true, true, false, normal, false) &&
         !WaitForXellBeforeGeneration(false, false, false) &&
         WaitForXellBeforeGeneration(true, false, false) &&
         WaitForXellBeforeGeneration(false, true, false) &&
         WaitForXellBeforeGeneration(false, false, true) &&
         !rules::Wanted(true, true, true, normal, false) &&
         !rules::Wanted(true, true, false, normal, true) &&
         !rules::Wanted(false, true, false, normal, false) &&
         !rules::Wanted(true, false, false, normal, false) &&
         !CanSchedulePresents(true, true, false, false, false, true) &&
         !CanSchedulePresents(true, false, true, false, false, true) &&
         !CanSchedulePresents(true, false, false, true, true, true) &&
         !CanSchedulePresents(true, false, false, true, false, true) &&
         !CanSchedulePresents(true, false, false, false, true, true) &&
         !CanSchedulePresents(false, false, false, false, false, true);
}

bool TestRefreshPlanning() {
  rules::Plan plan;
  plan.latency = 20;
  if (rules::AdvanceRefresh(plan, 95, 10, 1, 10, 10) != 0 || plan.target != 120) return false;
  if (rules::AdvanceRefresh(plan, 105, 10, 1, 10, 10) != 10 || plan.target != 130) return false;
  if (rules::AdvanceRefresh(plan, 131, 10, 1, 10, 10) != 30 || plan.target != 160) return false;
  if (rules::AdvanceRefresh(plan, 150, 10, 1, 8, 8) != 0 || plan.target != 176) return false;
  return rules::AdvanceRefresh(plan, 165, 10, 1, 8, 8) == 16 && plan.target == 192;
}

// A non-divisible cap carries its remainder across refresh boundaries.
bool TestFractionalCadence() {
  for (const auto [period, refresh] : {std::pair<int64_t, int64_t>{24, 10}, {240, 100}, {1000, 990}}) {
    rules::Plan plan;
    plan.latency = 1;
    rules::AdvanceRefresh(plan, 1, period, 1, refresh, 1);
    const int64_t first = plan.target;
    for (int i = 0; i < 1000; ++i) {
      const int64_t step = rules::AdvanceRefresh(plan, 1, period, 1, refresh, 1);
      if (step < refresh || step % refresh != 0) return false;
    }
    if (std::abs((plan.target - first) - 1000 * period) > refresh) return false;
  }
  // 60 FPS on a 144 Hz display: over 1,000 updates the mean is 60 FPS.
  constexpr int64_t display_clock = 7'200'000;
  rules::Plan sixty;
  sixty.latency = 1;
  rules::AdvanceRefresh(sixty, 1, display_clock / 60, 1, display_clock / 144, 1);
  const int64_t first = sixty.target;
  for (int i = 0; i < 1000; ++i)
    rules::AdvanceRefresh(sixty, 1, display_clock / 60, 1, display_clock / 144, 1);
  const double fps = 1000.0 * display_clock / (sixty.target - first);
  if (fps < 59.99 || fps > 60.01) return false;
  rules::Plan fast;
  fast.latency = 1;
  rules::AdvanceRefresh(fast, 1, 3, 1, 10, 1);
  for (int i = 0; i < 100; ++i)
    if (rules::AdvanceRefresh(fast, 1, 3, 1, 10, 1) != 10) return false;
  return true;
}

// A limit within a fifth of a percent of a whole number of blanks counts blanks: every
// step is the same. A limit further off keeps its own mean, also one FPS below a fast screen.
bool TestLimitFollowsScreen() {
  constexpr int64_t frequency = 60'000'000;
  constexpr int64_t ntsc = 1'001'000;  // 59.94 Hz
  constexpr int64_t fast = 999'667;    // 60.02 Hz
  struct Case { int cap; int64_t refresh; int64_t blanks; };
  for (const Case c : {Case{30, ntsc, 2}, Case{60, ntsc, 1}, Case{60, fast, 1}, Case{30, fast, 2}, Case{120, ntsc / 2, 1}})
    for (const int64_t phase : {int64_t{1}, int64_t{0}}) {  // with and without display statistics
      rules::Plan plan;
      plan.latency = 1;
      rules::AdvanceRefresh(plan, 1, frequency / c.cap, 1, c.refresh, phase);
      for (int i = 0; i < 4000; ++i)
        if (rules::AdvanceRefresh(plan, 1, frequency / c.cap, 1, c.refresh, phase) != c.blanks * c.refresh) return false;
    }
  struct Own { int cap; int hz; };
  for (const Own c : {Own{58, 60}, Own{239, 240}, Own{359, 360}, Own{30, 144}, Own{30, 165}}) {
    const int64_t period = frequency / c.cap, refresh = frequency / c.hz;
    if (rules::FollowRefresh(period, refresh) != period) return false;
    rules::Plan own;
    own.latency = 1;
    rules::AdvanceRefresh(own, 1, period, 1, refresh, 1);
    const int64_t first = own.target;
    for (int i = 0; i < 100 * c.cap; ++i) rules::AdvanceRefresh(own, 1, period, 1, refresh, 1);
    if (std::abs(own.target - first - 100 * c.cap * period) > refresh) return false;
  }
  return true;
}

bool TestRefreshMeasuredPhase() {
  constexpr int64_t frequency = 60'000'000;
  constexpr int64_t actual = 1'001'000;  // 60000/1001 Hz
  for (uint32_t nominal : {59u, 60u}) {
    RefreshMeasurement measurement;
    rules::Plan plan;
    plan.latency = actual;
    for (int frame = 1; frame <= 1100; ++frame) {
      const int64_t phase = frame * actual;
      const int64_t measured = measurement.Observe(nominal, frame, phase, frequency);
      const int64_t refresh = measured ? measured : frequency / nominal;
      const int64_t step = rules::AdvanceRefresh(plan, phase, actual, frequency / 1000.0, refresh, phase, nominal);
      // Once feedback has enough samples, no interval misses a real vblank.
      if (frame > 32 && ((plan.target - phase) % actual != 0 || step != actual)) return false;
    }
    if (measurement.period != actual) return false;
    // Repeated samples must not divide by zero or erase a valid estimate.
    if (measurement.Observe(nominal, 1100, 1100 * actual, frequency) != actual) return false;
    // A new output mode must discard the old measurement.
    if (measurement.Observe(120, 1101, 1101 * actual, frequency) != 0) return false;
  }
  return true;
}

bool TestRefreshLateAndLiveCap() {
  rules::Plan plan;
  plan.latency = 1;
  rules::AdvanceRefresh(plan, 1, 24, 1, 10, 1);
  for (int i = 0; i < 100; ++i) rules::AdvanceRefresh(plan, 1, 24, 1, 10, 1);
  const int64_t late = plan.target + 37;
  rules::AdvanceRefresh(plan, late, 24, 1, 10, 1);
  if (plan.target < late + 1) return false;
  int64_t first = plan.target;
  for (int i = 0; i < 1000; ++i) rules::AdvanceRefresh(plan, 1, 24, 1, 10, 1);
  if (std::abs(plan.target - first - 24000) > 10) return false;
  first = plan.target;
  for (int i = 0; i < 1000; ++i) rules::AdvanceRefresh(plan, 1, 30, 1, 10, 1);
  return std::abs(plan.target - first - 30000) <= 10;
}

bool TestNoStatistics() {
  constexpr int64_t frequency = 60'000'000;
  constexpr int64_t actual = 1'001'000;  // 60000/1001 Hz
  if (RefreshPeriodFromRate(frequency, 60000, 1001) != actual ||
      RefreshPeriodFromRate(frequency, 0, 1001) != 0) return false;
  for (int reported : {59, 60}) {
    rules::Plan plan, free_plan;
    plan.latency = free_plan.latency = 1;
    int drift_ticks = 0;
    int64_t previous_screen = 0;
    constexpr int64_t display_phase = 200000;
    for (int frame = 0; frame < 3000; ++frame) {
      rules::AdvanceRefresh(plan, 1, actual, 1, actual, 0, reported);
      rules::Advance(free_plan, 1, actual, 1);
      drift_ticks += plan.target != free_plan.target;
      const int64_t delta = plan.target - display_phase;
      const int64_t screen = display_phase + (delta > 0 ? (delta + actual - 1) / actual : delta / actual) * actual;
      if (previous_screen && screen - previous_screen != actual) ++drift_ticks;
      previous_screen = screen;
    }
    if (drift_ticks) return false;
  }
  // Different unknown display phases do not move an unaligned plan.
  for (int hz : {144, 240}) {
    for (int phase = 1; phase <= 50; ++phase) {
      rules::Plan plan, free_plan;
      plan.latency = free_plan.latency = 1;
      for (int frame = 0; frame < 100; ++frame) {
        rules::AdvanceRefresh(plan, phase, 100000, 1, 7200000 / hz, 0, hz);
        rules::Advance(free_plan, phase, 100000, 1);
        if (plan.target != free_plan.target) return false;
      }
    }
  }
  return true;
}

bool TestMeasuredPeriodBounds() {
  constexpr int64_t frequency = 60'000'000;
  RefreshMeasurement vrr;
  vrr.Observe(240, 1, 1'000'000, frequency);
  if (vrr.Observe(240, 31, 1'000'000 + 30 * 402'000, frequency) != 0) return false;
  for (uint32_t hz : {59u, 60u}) {
    RefreshMeasurement fixed;
    fixed.Observe(hz, 1, 1'000'000, frequency);
    if (fixed.Observe(hz, 31, 1'000'000 + 30 * 1'001'000, frequency) != 1'001'000) return false;
  }
  return true;
}

bool TestStaleDisplayStatistics() {
  const int64_t now = QpcNow();
  const int64_t ms = QpcFrequency() / 1000;
  SetPacingRefresh(240, QpcFrequency() / 240);
  PresentSchedule schedule;
  const int64_t refresh = QpcFrequency() / 240;
  for (int n = 0; n <= 30; ++n) {
    const int64_t shown = now - (31 - n) * refresh;
    schedule.NotePresented(101 + n, shown - ms, shown - ms, shown - 2 * ms, 0);
    schedule.NoteOnScreen(101 + n, shown, 100 + n);
  }
  const bool acquired = PacingRefreshPhase(now) == now - refresh;
  // Advancing the present number with the same screen timestamp is invalid,
  // even when both frames were already submitted.
  schedule.NotePresented(132, now - 2 * refresh, now - 2 * refresh, now - 2 * refresh, 0);
  schedule.NoteOnScreen(132, now - refresh, 130);
  const bool repeated_rejected = PacingRefreshPhase(now) == 0;
  // A second failure mode observed in traces: the timestamp predates work.
  schedule.NotePresented(133, now - ms, now - ms, now - 2 * ms, 0);
  schedule.NoteOnScreen(133, now - refresh, 130);
  const bool stale_rejected = PacingRefreshPhase(now) == 0;
  SetPacingRefresh(0);
  PresentReport reports[128];
  TakePresentReports(reports, 128);
  return acquired && repeated_rejected && stale_rejected;
}

bool TestRefreshCarryRecovery() {
  for (int hz : {60, 144}) {
    PresentSchedule schedule;
    const int64_t refresh = kFrequency / hz;
    int64_t target = kFrequency;
    schedule.Due(target, target - refresh, kFrequency, refresh);
    target += refresh;
    schedule.Due(target, target + kFrequency / 10, kFrequency, refresh);
    for (int frame = 0; frame < 250; ++frame) {
      target += refresh;
      const int64_t due = schedule.Due(target, target - refresh, kFrequency, refresh);
      if (frame == 249 && due != target - refresh / 2) return false;
    }
  }
  return true;
}

bool TestRefreshCarryMode() {
  PresentSchedule schedule;
  constexpr int64_t refresh = 10 * kTicksPerMs;
  constexpr int64_t target = 100 * kTicksPerMs;
  schedule.Due(target, target - refresh, kFrequency, refresh, 1);
  schedule.Due(target + refresh, target + refresh + kTicksPerMs, kFrequency, refresh, 1);
  const int64_t retained = schedule.Due(target + 2 * refresh, target + refresh, kFrequency, refresh + 1, 1);
  if (retained <= target + 2 * refresh - refresh / 2 + kTicksPerMs) return false;
  const int64_t changed = schedule.Due(target + 3 * refresh, target + 2 * refresh, kFrequency, refresh + 1, 2);
  if (changed != target + 3 * refresh - (refresh + 1) / 2) return false;
  // A two-refresh cap has no extra blank to absorb a miss.
  schedule.Due(target + 5 * refresh, target + 5 * refresh + kTicksPerMs, kFrequency, refresh, 2);
  const auto slower = schedule.Due(target + 7 * refresh, target + 6 * refresh, kFrequency, refresh, 2);
  return slower == target + 8 * refresh - refresh / 2 - kFrequency * 15 / 100000;
}

bool TestFractionalMiss(int hz, int cap) {
  const int64_t refresh = kFrequency / hz;
  const int64_t phase = kFrequency;
  rules::Plan plan;
  PresentSchedule schedule;
  int64_t previous = 0;
  for (int i = 0; i < 32; ++i) {
    // Keep readiness out of the way so only the cap selects long steps.
    const auto step = rules::AdvanceRefresh(plan, phase, kFrequency / cap, kTicksPerMs, refresh, phase);
    auto lookahead = plan;
    const auto following = rules::AdvanceRefresh(lookahead, phase, kFrequency / cap, kTicksPerMs, refresh, phase);
    const bool miss = step == refresh && following == 2 * refresh;
    const auto ready = plan.target + (miss ? kTicksPerMs : -refresh);
    const auto due = schedule.Due(plan.target, ready, kFrequency, refresh, hz, plan.skipped_refresh);
    if (plan.skipped_refresh) return false;
    if (previous && step == 2 * refresh) {
      const auto shown = phase + ((std::max(ready, due) - phase) / refresh + 1) * refresh;
      return shown - previous == step;
    }
    previous = miss ? plan.target + refresh : 0;
  }
  return false;
}

bool TestRecoveryMark() {
  constexpr int64_t refresh = 16 * kTicksPerMs;
  const auto advance = [&](rules::Plan& plan, int64_t offset, int64_t phase = kFrequency) {
    rules::AdvanceRefresh(plan, kFrequency + offset - static_cast<int64_t>(plan.latency), refresh, kTicksPerMs, refresh, phase);
  };
  rules::Plan plan;
  plan.latency = rules::kLatencyMaxMs * kTicksPerMs;
  advance(plan, 1);
  advance(plan, refresh + 2);  // Later than ideal, still the same blank.
  if (plan.skipped_refresh) return false;
  auto light = plan;
  light.latency -= refresh;
  advance(light, 4 * refresh);
  if (light.skipped_refresh) return false;
  auto slower = plan;
  slower.step = 2 * refresh;
  advance(slower, 4 * refresh);
  if (slower.skipped_refresh) return false;
  advance(plan, 4 * refresh);
  if (!plan.skipped_refresh) return false;
  advance(plan, 5 * refresh, 0);
  return !plan.skipped_refresh;
}

bool TestMarkedRecovery() {
  constexpr int64_t refresh = 16 * kTicksPerMs;
  const int64_t target = kFrequency;
  for (bool skipped : {false, true}) {
    PresentSchedule schedule;
    schedule.Due(target, target + kTicksPerMs, kFrequency, refresh);
    const PresentTarget next(target + 2 * refresh, skipped);
    const auto due = schedule.Due(next.Qpc(), target + refresh, kFrequency, refresh, 0, next.SkippedRefresh());
    const auto carry = skipped ? 0 : refresh - kFrequency * 15 / 100000;
    if (due != target + 2 * refresh - refresh / 2 + carry) return false;
  }
  return true;
}

bool TestRefreshDeadline() {
  PresentSchedule schedule;
  const int64_t refresh = 10 * kTicksPerMs;
  const int64_t target = 100 * kTicksPerMs;
  if (schedule.Due(target, target - refresh, kFrequency, refresh) != target - refresh / 2) return false;
  if (schedule.Due(target + refresh, target + refresh + kTicksPerMs, kFrequency, refresh) != 0) return false;
  if (schedule.Due(target + 2 * refresh, target + refresh, kFrequency, refresh) !=
      target + 3 * refresh - refresh / 2 - kFrequency * 15 / 100000) return false;
  schedule.Due(target + 3 * refresh, target + 30 * refresh, kFrequency, refresh);
  const int64_t due = schedule.Due(target + 4 * refresh, target + 4 * refresh, kFrequency, refresh);
  return due > target + 4 * refresh && due < target + 6 * refresh - refresh / 2;
}

// The sink sees the held frames at the planned interval, even when their
// readiness alternates. The unheld control must fail the same assertion.
bool TestPresentDeadline(bool hold) {
  struct Clock { int64_t now = 100 * kTicksPerMs; } clock;
  struct Sink { std::vector<int64_t> shown; void Present(int64_t now) { shown.push_back(now); } } sink;
  rules::Plan plan;
  plan.latency = 20 * kTicksPerMs;
  PresentSchedule schedule;
  for (int i = 0; i < 8; ++i) {
    const int64_t start = (100 + 10 * i) * kTicksPerMs;
    rules::Advance(plan, start, 10 * kTicksPerMs, kTicksPerMs);
    clock.now = start + (i % 2 ? 7 : 3) * kTicksPerMs;
    const int64_t due = schedule.Due(plan.target, clock.now, kFrequency);
    if (hold && due) clock.now = std::max(clock.now, due);
    sink.Present(clock.now);
  }
  for (size_t i = 1; i < sink.shown.size(); ++i) {
    if (sink.shown[i] - sink.shown[i - 1] != 10 * kTicksPerMs) return false;
  }
  return true;
}

bool TestPlatformClockWait() {
  const int64_t frequency = QpcFrequency();
  const int64_t start = QpcNow();
  if (frequency <= 0 || start <= 0) return false;
  const int64_t deadline = start + frequency / 500;
  BlockUntilQpc(deadline);
  return QpcNow() >= deadline;
}

bool TestReadinessFeedback() {
  PresentSchedule schedule;
  const int64_t target = 20 * kTicksPerMs;
  const int64_t ready = 22 * kTicksPerMs;
  const int64_t wait = DeadlineWaitTicks(10 * kTicksPerMs, 15 * kTicksPerMs, 14 * kTicksPerMs);
  // Carry still sees the actual submission as late. Feedback reports two ms early.
  const int64_t due = schedule.Due(target, ready, kFrequency);
  schedule.NotePresented(0, target, due, ready, wait);
  PresentReport report{};
  return due == 0 && TakePresentReports(&report, 1) == 1 && report.target == target &&
         report.late == -2 * kTicksPerMs && !report.on_screen &&
         DeadlineWaitTicks(15 * kTicksPerMs, 16 * kTicksPerMs, 14 * kTicksPerMs) == 0;
}

struct PresentReportAt {
  int64_t shown;
  int64_t target;
  int64_t late;
};

enum class DisplayPath { Phase, Interval, Vulkan };

// Hold phase availability fixed to isolate cadence from statistics dropouts.
// A CPU-bound update overlaps a short renderer as in Simulate below. Assume
// submitted GPU work has finished by the first blank after Present.
bool DisplayRun(int hz, int work, bool jitter, DisplayPath path, bool miss = false, unsigned delays = 0) {
  const bool aligned = path == DisplayPath::Phase;
  const bool fifo = path == DisplayPath::Vulkan;
  const int64_t frequency = QpcFrequency();
  const double ms = frequency / 1000.0;
  const int64_t refresh = (frequency + hz / 2) / hz;
  const int64_t phase = frequency;
  const int64_t tail = frequency / 2000;
  rules::Plan plan;
  PresentSchedule schedule;
  struct Feedback {
    int64_t at;
    PresentReport report;
  };
  struct Flip {
    int64_t at;
    uint32_t id;
  };
  std::deque<Feedback> feedback;
  std::deque<Flip> queue;
  std::map<int, int> histogram;
  int64_t start = phase + frequency / 1000;
  int64_t release = 0, ready = 0, presented = 0, shown = 0;
  int64_t elapsed = 0, worst = 0, previous_due = 0;
  int64_t lost = 0;
  bool at_bound = false;
  uint32_t random = 42;
  constexpr int samples = 1200;
  constexpr int warmup = 600;
  constexpr unsigned first_delay = 660;
  constexpr unsigned next_spike = 720;
  SetPacingRefresh(hz, refresh);
  for (uint32_t i = 1; i <= warmup + samples; ++i) {
    const auto step = rules::Update(plan, start, ms, [&] {
      while (!feedback.empty() && feedback.front().at <= start) {
        const auto r = feedback.front().report;
        feedback.pop_front();
        if (r.on_screen) rules::NoteScreen(plan, r.late / ms);
        else if (auto update = rules::StartOf(plan, r.target))
          rules::NoteReady(plan, (r.target + r.late - update) / ms);
      }
    }, [&] { return frequency / 60; }, refresh, aligned ? phase : 0, hz);
    random = 1664525u * random + 1013904223u;
    const int noise = jitter ? int((random >> 8) % 4001) - 2000 : 0;
    start = std::max(start + (work * 1000 + noise) * frequency / 1000000, release);
    // A renderer near its budget with isolated 25-40 ms spikes. Delay
    // consecutive flips between spikes, leaving time to drain before the next.
    int render_us = 3000;
    if (delays) render_us = i % 90 == 0 ? 25000 + int(random % 15001) : 12000 + int(random % 6001);
    const int64_t prepared = std::max(start, ready) + render_us * frequency / 1000000 - tail;
    release = std::max(prepared, presented);
    // Three images, one scanning out. Model back pressure at Vulkan
    // acquire or at DXGI Present (latency two, sync interval one).
    const int64_t slot = queue.size() >= 2 ? queue.front().at : 0;
    ready = (fifo ? std::max(release, slot) : release) + tail;
    const auto due = schedule.Due(plan.target, ready, frequency, aligned ? refresh : 0, hz, plan.skipped_refresh);
    presented = std::max({ready, due, slot});
    schedule.NotePresented(i, plan.target, due, ready, DeadlineWaitTicks(prepared, release, previous_due));
    previous_due = due;
    Flip last{};
    while (!queue.empty() && queue.front().at <= presented) {
      last = queue.front();
      queue.pop_front();
    }
    if (!fifo && last.id) schedule.NoteOnScreen(last.id, last.at, uint32_t((last.at - phase) / refresh));
    PresentReport reports[2];
    const auto count = TakePresentReports(reports, 2);
    for (uint32_t j = 0; j < count; ++j) feedback.push_back({presented, reports[j]});
    const auto blank = phase + ((presented - phase) / refresh + 1) * refresh;
    const bool delayed = (miss && i == warmup + 1) || (i >= first_delay && i < first_delay + delays);
    const auto next = std::max(blank, shown + refresh) + (delayed ? refresh : 0);
    if (delays && i >= first_delay && i < next_spike) {
      lost += (next - shown) / refresh - 1;
      at_bound |= plan.need_ms > plan.bound_ms && plan.latency >= plan.bound_ms * ms;
    }
    queue.push_back({next, i});
    if (i > warmup) {
      const auto interval = next - shown;
      ++histogram[int(interval / refresh)];
      elapsed += interval;
      worst = std::max({worst, step - interval, interval - step});
    }
    shown = next;
  }
  SetPacingRefresh(0);
  if (delays) {
    std::printf("%u delayed flips cost %lld refreshes, bound reached %d\n", delays,
                static_cast<long long>(lost), at_bound);
    return at_bound && lost == delays;
  }
  std::printf("%dHz %dms jitter=%d %s %.3f fps max-step-error=%.3fms refreshes", hz, work,
              jitter, fifo ? "Vulkan" : aligned ? "phase" : "interval", samples * double(frequency) / elapsed,
              worst / ms);
  for (auto [n, count] : histogram) std::printf(" %dx%d", n, count);
  std::puts("");
  // With a stable grid and enough GPU headroom, every simulated step
  // should match scanout. Count a sustained half-rate lock as a failure too.
  return plan.reanchors == 0 && (!aligned || (worst == 0 && elapsed < samples * 2 * (frequency / 60)));
}

struct Startup {
  bool capped = false;
  double final_latency = 0;
  double final_step = 0;
  int capped_tail = 0;
  int reanchors = 0;
  int unheld_tail = 0;
};

// The guest overlaps its next update with the renderer and cannot hand it
// over until the previous swap returns. The render thread has one held image.
Startup Simulate(int64_t guest_work, int64_t render_work, bool startup_pause, bool recover, double display_ms,
                 int cap_hz = 0, int refresh_hz = 0, int skip_from = 0, int skip_count = 0) {
  constexpr int kFrames = 2400;
  constexpr int kTailFrames = 400;
  rules::Plan plan;
  PresentSchedule schedule;
  std::deque<PresentReportAt> reports;
  const int64_t period = cap_hz ? kFrequency / cap_hz : kTicksPerMs;
  const int64_t refresh = refresh_hz ? kFrequency / refresh_hz : 0;
  const int64_t phase = refresh_hz ? kTicksPerMs : 0;
  int64_t start = 100 * kTicksPerMs;
  int64_t previous_release = 0;
  int64_t previous_ready = 0;
  int64_t previous_due = 0;
  Startup result;
  for (int frame = 0; frame < kFrames; ++frame) {
    const int64_t step = rules::Update(plan, start, kTicksPerMs, [&] {
      while (!reports.empty() && reports.front().shown <= start) {
        const auto report = reports.front();
        reports.pop_front();
        const int64_t update = rules::StartOf(plan, report.target);
        if (update != 0) {
          rules::NoteReady(plan, static_cast<double>(report.target + report.late - update) / kTicksPerMs);
        }
        rules::NoteScreen(plan, display_ms);
      }
    }, [period] { return period; }, refresh, phase, refresh_hz);
    if (frame > 0 && step == 0) ++result.reanchors;

    const int64_t pause = frame == 0 && startup_pause ? 116 * kTicksPerMs - guest_work - render_work : 0;
    const int64_t handover = std::max(start + guest_work + pause, previous_release);
    const int64_t prepared = std::max(handover, previous_ready) + render_work - kSubmitTail;
    const int64_t wait_end = std::max(prepared, previous_due);
    const int64_t ready = wait_end + kSubmitTail;
    const int64_t wait = recover ? DeadlineWaitTicks(prepared, wait_end, previous_due) : 0;
    const bool skipped = frame >= skip_from && frame < skip_from + skip_count;
    int64_t due = 0;
    if (!skipped) {
      due = schedule.Due(plan.target, ready, kFrequency, refresh, refresh_hz);
      if (due == 0 && frame >= kFrames - kTailFrames) ++result.unheld_tail;
      reports.push_back({std::max(ready, due), plan.target, ReadinessLateness(plan.target, ready, wait)});
    }
    previous_release = wait_end;
    previous_ready = ready;
    previous_due = due;
    start = handover;

    const bool capped = plan.latency >= rules::kLatencyMaxMs * kTicksPerMs;
    result.capped |= capped;
    if (frame >= kFrames - kTailFrames && capped) ++result.capped_tail;
  }
  result.final_latency = plan.latency / kTicksPerMs;
  result.final_step = plan.step / kTicksPerMs;
  return result;
}

bool TestStartup(bool recover, double display_ms) {
  const Startup result = Simulate(2 * kTicksPerMs, 3 * kTicksPerMs, true, recover, display_ms);
  std::printf("startup with %.0f ms display feedback: cap reached %s, %d capped tail updates, "
              "latency %.2f ms, step %.2f ms\n",
              display_ms, result.capped ? "yes" : "no", result.capped_tail, result.final_latency, result.final_step);
  return result.capped_tail == 0 && result.final_latency < 20.0 && result.final_step < 4.0;
}

bool TestSlowWork(int stage_ms) {
  const Startup result = Simulate(stage_ms * kTicksPerMs, stage_ms * kTicksPerMs, false, true, 12.0);
  std::printf("slow work %d + %d ms: latency %.2f ms, step %.2f ms\n", stage_ms, stage_ms,
              result.final_latency, result.final_step);
  return result.final_latency >= 2 * stage_ms && result.final_latency < rules::kLatencyMaxMs &&
         result.final_step >= stage_ms - 0.05 && result.final_step <= stage_ms + 0.05;
}

Startup HorizonSim(int cap_hz, int refresh_hz, int skip_from, int skip_count) {
  return Simulate(3 * kTicksPerMs, 4 * kTicksPerMs, false, true, 2.0,
                  cap_hz, refresh_hz, skip_from, skip_count);
}

bool TestHorizonSteady() {
  bool pass = true;
  for (const int refresh : {0, 60, 120}) {
    for (const int cap : {60, 30, 20, 15, 10}) {
      const Startup run = HorizonSim(cap, refresh, 100000, 0);
      if (run.reanchors != 0 || run.unheld_tail != 0) {
        std::printf("steady cap %d at %d Hz: %d reanchors, %d unheld in tail\n",
                    cap, refresh, run.reanchors, run.unheld_tail);
        pass = false;
      }
    }
  }
  return pass;
}

bool TestHorizonSingleSkip() {
  bool pass = true;
  for (const int refresh : {0, 60, 120}) {
    for (const int cap : {60, 30}) {
      const Startup run = HorizonSim(cap, refresh, 1000, 1);
      if (run.reanchors != 0) {
        std::printf("single skip cap %d at %d Hz: %d reanchors\n", cap, refresh, run.reanchors);
        pass = false;
      }
    }
  }
  return pass;
}

bool TestHorizonBurstRecovers() {
  bool pass = true;
  for (const int refresh : {0, 60, 120}) {
    for (const int cap : {60, 30, 20, 15, 10}) {
      const Startup run = HorizonSim(cap, refresh, 1000, 8);
      if (run.reanchors == 0 || run.unheld_tail != 0) {
        std::printf("burst cap %d at %d Hz: %d reanchors, %d unheld in tail\n",
                    cap, refresh, run.reanchors, run.unheld_tail);
        pass = false;
      }
    }
  }
  return pass;
}
// A replay of a race recorded at one rate, watched with the limit at another, lasts as long as the
// race: each update is planned with the step its record holds, and the limit is back with the first
// update outside the replay.
bool TestReplayKeepsItsRecordedTime() {
  bool pass = true;
  for (const int recorded : {30, 60, 90, 144}) {
    for (const int cap : {30, 60, 120, 0}) {
      rules::Plan plan;
      int64_t now = 100 * kTicksPerMs, first = 0, live_start = 0;
      const int updates = 300;
      // The game's own argument to its clock: the recorded step in the replay, -1 otherwise.
      for (int i = 0; i <= updates + 60; ++i) {
        const bool playing = i <= updates;
        const double step = mc::pacing::ReplayStepFrom(playing, playing ? 1.0 / recorded : -1.0);
        const double period_us = mc::pacing::UpdatePeriodUs(step, cap);
        const int64_t period = period_us > 0.0 ? int64_t(period_us * kTicksPerMs / 1000.0) : kTicksPerMs;
        rules::Update(plan, now, kTicksPerMs, [] {}, [period] { return period; });
        // The next update starts its planned latency ahead of the next frame.
        now = std::max(now + kTicksPerMs / 2, plan.target - int64_t(plan.latency));
        if (i == 0) first = plan.target;
        if (i == updates) {
          const double seconds = double(plan.target - first) / kFrequency;
          const double wanted = double(updates) / recorded;
          if (seconds < wanted * 0.995 || seconds > wanted * 1.005) {
            std::printf("record %d, cap %d: replay took %.3f s, race %.3f s\n", recorded, cap, seconds, wanted);
            pass = false;
          }
        }
        if (i == updates + 1) live_start = plan.target;
      }
      const double live = double(plan.target - live_start) / kFrequency / 59.0;
      const double wanted = cap > 0 ? 1.0 / cap : 0.001;
      if (live < wanted * 0.99 || live > wanted * 1.01) {
        std::printf("record %d, cap %d: %.3f ms a frame after the replay\n", recorded, cap, live * 1000.0);
        pass = false;
      }
    }
  }
  return pass;
}

// A vendor's own limiter is told of no limit while a replay plays.
bool TestReplayVendorLimit() {
  return mc::pacing::VendorFrameLimit(1.0 / 90, 30) == 0 && mc::pacing::VendorFrameLimit(0.0, 30) == 30 &&
         mc::pacing::ReplayStepFrom(true, -1.0) == 0.0 && mc::pacing::ReplayStepFrom(false, 1.0 / 60) == 0.0 &&
         mc::pacing::UpdatePeriodUs(0.0, 0) == 0.0;
}

// The whole loop, with the game's threads: the update thread takes the hand-over,
// waits in the driver (low latency), reads the clock and runs; the guest render
// thread draws the frame handed over and swaps; the host render thread holds one
// image; the GPU works through the submitted frames. All times in ticks.
struct GameLoad {
  int cap = 60;              // FPS limit, 0 = none
  int refresh_hz = 0;        // V-Sync at this rate, 0 = off
  double gpu_ms = 12;        // GPU time of a frame
  double update_ms = 5;      // the update, after its clock read
  double render_ms = 1.4;    // the guest render thread, from the hand-over to its swap
  bool low_latency = true;   // the driver's wait before the update's clock read
  // The driver is handed no frame interval (the pacer alone keeps the limit): it
  // only waits for the queued GPU work, and returns this long before its end.
  double wake_early_ms = 0;
  double start_ms = 0;       // a long first update (the camera leaving for the map)
  bool carry_missed_refresh = false;  // the setting of that name
  int held_flip_frame = -1;  // this frame's flip waits this much longer for the screen
  double held_flip_ms = 0;
  bool present_blocks = false;  // DXGI's queue: Present waits while two frames wait for a refresh
};

struct GameResult {
  double latency = 0;        // median, clock read to screen, ms
  double input = 0;          // median, the input read (after the driver's wait) to screen, ms
  double shortest = 1e9;     // between presents, ms
  double longest = 0;
  int frames = 0;
  int bunched = 0;           // presents under half a mean step after the one before
  int untimed = 0;           // swaps that found no clock read since the swap before
  int untimed_ever = 0;      // the same, from the first frame on
  int uneven = 0;            // presents more than 1 ms from the mean step
  int screen_changes = 0;    // frames on screen for another time than the frame before
  double settled = 0;        // median latency from two seconds after the held flip, ms
  std::vector<int64_t> intervals;  // between presents, ticks
};

// `clock_gate` is the old rule: a swap got its frame's time only when the update
// thread had read the clock since the swap before.
GameResult GameRun(const GameLoad& load, bool clock_gate) {
  constexpr int kFrames = 1800;
  constexpr int kWarmup = 900;
  const auto ticks = [](double ms) { return static_cast<int64_t>(ms * kTicksPerMs); };
  const int64_t period = load.cap ? kFrequency / load.cap : kTicksPerMs;
  const int64_t refresh = load.refresh_hz ? kFrequency / load.refresh_hz : 0;
  const int64_t phase = load.refresh_hz ? kFrequency : 0;
  const int64_t record = ticks(1.5);
  rules::Plan plan;
  PresentSchedule schedule;
  rules::FrameTarget<PresentTarget> handed;
  struct Report {
    int64_t at;
    PresentReport report;
  };
  struct Frame {
    int64_t start = 0, clock = 0, done = 0, target = 0;
    bool skipped = false;
  };
  struct Image {
    bool held = false;
    int frame = 0;
    int64_t due = 0, ready = 0, waited = 0, target = 0, gpu_done = 0;
  };
  std::deque<Report> reports;
  std::vector<Frame> frames(kFrames + 2);
  std::vector<std::pair<int64_t, int64_t>> submitted;  // submit time, GPU completion
  std::vector<double> latencies, from_input, settled;
  int64_t last_present = 0, last_screen = 0;
  GameResult result;
  std::vector<int64_t>& intervals = result.intervals;
  int64_t intervals_total = 0;
  SetPacingRefresh(load.refresh_hz, refresh);
  // Plans the update that starts at `now`.
  const auto update = [&](int index, int64_t now) {
    Frame& f = frames[index];
    f.start = now;
    rules::Update(plan, now, kTicksPerMs, [&] {
      while (!reports.empty() && reports.front().at <= now) {
        const auto r = reports.front().report;
        reports.pop_front();
        if (r.on_screen) {
          rules::NoteShown(plan, r.planned, static_cast<double>(r.late) / kTicksPerMs,
                           static_cast<double>(r.behind) / kTicksPerMs, kTicksPerMs, !load.carry_missed_refresh);
        } else if (const auto start = rules::StartOf(plan, r.target)) {
          if (r.late > 0) rules::NoteNotReady(plan);
          rules::NoteReady(plan, static_cast<double>(r.target + r.late - start) / kTicksPerMs);
        }
      }
    }, [period] { return period; }, refresh, phase, load.refresh_hz);
    f.target = plan.target;
    f.skipped = rules::DropsCarry(plan, load.carry_missed_refresh);
    // The driver waits until the GPU has finished what it was given.
    int64_t wake = now;
    if (load.low_latency)
      for (const auto& [at, finished] : submitted)
        if (at <= now) wake = std::max(wake, finished - ticks(load.wake_early_ms));
    f.clock = wake + ticks(0.05);
    f.done = f.clock + ticks(index == kWarmup / 2 && load.start_ms ? load.start_ms : load.update_ms);
  };
  std::deque<int64_t> queued;
  int64_t last_shown = 0;
  const auto present = [&](const Image& image, int64_t at) -> int64_t {
    // DXGI: with two frames waiting for their refresh, Present blocks until one is out.
    if (load.present_blocks && queued.size() >= 2) at = std::max(at, queued[queued.size() - 2]);
    int64_t screen = std::max(at, image.gpu_done);
    if (refresh) {
      if (image.frame == load.held_flip_frame) screen += ticks(load.held_flip_ms);
      screen = phase + (std::max<int64_t>(0, screen - phase) + refresh - 1) / refresh * refresh;
      screen = std::max(screen, last_screen + refresh);
    }
    if (image.target) {
      schedule.NotePresented(0, image.target, image.due, image.ready, image.waited);
      PresentReport report{};
      while (TakePresentReports(&report, 1) == 1) reports.push_back({at, report});
      const int64_t planned = image.due ? image.due + refresh / 2 : image.ready;
      reports.push_back({screen, {image.target, screen - planned, true, image.target, screen - image.target}});
    }
    if (image.frame >= kWarmup) {
      const int64_t interval = at - last_present;
      intervals.push_back(interval);
      intervals_total += interval;
      latencies.push_back(static_cast<double>(screen - frames[image.frame].start) / kTicksPerMs);
      if (load.cap && image.frame >= load.held_flip_frame + 2 * load.cap)
        settled.push_back(latencies.back());
      from_input.push_back(static_cast<double>(screen - frames[image.frame].clock) / kTicksPerMs);
    }
    last_present = at;
    if (image.frame >= kWarmup) {
      result.screen_changes += last_shown && std::abs(screen - last_screen - last_shown) > 3 * kTicksPerMs;
      last_shown = screen - last_screen;
    }
    last_screen = screen;
    queued.push_back(screen);
    if (queued.size() > 4) queued.pop_front();
    return at;
  };
  update(0, kFrequency);
  int64_t released = 0, host_free = 0, gpu_done = 0, swap = 0;
  Image held;
  for (int k = 0; k < kFrames; ++k) {
    const int64_t hand_over = std::max(released, frames[k].done);
    handed.HandOver(PresentTarget{frames[k].target, frames[k].skipped});
    update(k + 1, hand_over);
    const int64_t previous_swap = swap;
    swap = hand_over + ticks(load.render_ms);
    bool clock_read = false;
    for (int j = std::max(0, k - 2); j <= k + 1; ++j)
      clock_read |= frames[j].clock > previous_swap && frames[j].clock <= swap;
    PresentTarget target = handed.TakeAtSwap();
    if (!clock_read && k > 0) ++result.untimed_ever;
    if (!clock_read && k >= kWarmup) ++result.untimed;
    if (clock_gate && !clock_read) target = {};
    int64_t at = std::max(swap, host_free) + record;
    int64_t waited = 0;
    if (held.held) {
      waited = DeadlineWaitTicks(at, std::max(at, held.due), held.due);
      const int64_t returned = present(held, held.due);
      at = std::max({at, held.due, returned});
      held.held = false;
    }
    int64_t submit = at + kSubmitTail;
    const int64_t finished = std::max(submit, gpu_done) + ticks(load.gpu_ms);
    host_free = std::max(submit, gpu_done);  // the frame ring: two slots
    gpu_done = finished;
    submitted.push_back({submit, finished});
    if (submitted.size() > 4) submitted.erase(submitted.begin());
    // Without V-Sync the guest is let go before the submit (ReleaseGuest); with it, after.
    released = refresh ? submit : at;
    const int64_t due = target.Qpc() ? schedule.Due(target.Qpc(), submit, kFrequency, refresh,
                                                    load.refresh_hz, target.SkippedRefresh())
                                     : 0;
    const Image image{due != 0, k, due, submit, waited, target.Qpc(), finished};
    if (due) {
      held = image;
    } else {
      const int64_t returned = present(image, submit);
      if (load.present_blocks) {
        host_free = std::max(host_free, returned);
        released = std::max(released, returned);
      }
    }
  }
  SetPacingRefresh(0);
  const int64_t mean = intervals_total / static_cast<int64_t>(intervals.size());
  for (const int64_t interval : intervals) {
    const double ms = static_cast<double>(interval) / kTicksPerMs;
    result.shortest = std::min(result.shortest, ms);
    result.longest = std::max(result.longest, ms);
    result.bunched += interval < mean / 2;
    result.uneven += std::abs(interval - mean) > kTicksPerMs;
  }
  result.frames = static_cast<int>(intervals.size());
  std::sort(latencies.begin(), latencies.end());
  result.latency = latencies[latencies.size() / 2];
  std::sort(settled.begin(), settled.end());
  if (!settled.empty()) result.settled = settled[settled.size() / 2];
  std::sort(from_input.begin(), from_input.end());
  result.input = from_input[from_input.size() / 2];
  return result;
}

// A swap that beats the next update's clock read still gets its frame's time.
// The log this comes from: 60 FPS limit, GPU 9 to 14 ms, the driver's low
// latency wait on, and a map view whose guest render thread takes 1.4 ms after
// a long first frame. The old rule presented every other frame at once: 31 ms,
// 2 ms, 31 ms, 2 ms.
bool TestSwapBeforeClockRead() {
  bool pass = true;
  for (const double gpu : {9.0, 10.0, 12.0, 13.0})
    for (const double early : {0.0, 1.5, 3.0}) {
      GameLoad load;
      load.gpu_ms = gpu;
      load.update_ms = 1.5;
      load.start_ms = 60;
      load.wake_early_ms = early;
      const GameResult old = GameRun(load, true);
      const GameResult now = GameRun(load, false);
      load.low_latency = false;
      const GameResult off = GameRun(load, true);
      const GameResult off_now = GameRun(load, false);
      std::printf("map view, GPU %.0f ms, driver %.1f ms early: old rule %.1f to %.1f ms between presents "
                  "(%d of %d bunched), now %.1f to %.1f; input to screen %.1f ms before, %.1f now, "
                  "%.1f with low latency off\n",
                  gpu, early, old.shortest, old.longest, old.bunched, old.frames, now.shortest, now.longest,
                  old.input, now.input, off_now.input);
      pass &= old.bunched > old.frames / 3 && old.longest > 28;
      pass &= now.bunched == 0 && now.shortest > 16 && now.longest < 17.5;
      // Without the driver's wait there is no pair; with the fix it still reads input later.
      pass &= off.bunched == 0 && off.untimed_ever == 0 && now.input <= off_now.input + 0.01;
    }
  return pass;
}

// The display holds one flip for five refreshes while the game runs at the screen's
// rate. The frames after it must not wait for the miss: held back two refreshes, they
// stall the game's hand-over, miss again and go on alternating for seconds.
bool TestHeldFlipCostsItself() {
  GameLoad load;
  load.refresh_hz = 60;
  load.low_latency = false;
  load.gpu_ms = 12.5;
  load.update_ms = 9;
  load.render_ms = 4;
  load.held_flip_frame = 1000;
  load.held_flip_ms = 88;
  load.present_blocks = true;
  const int now = GameRun(load, false).screen_changes;
  load.carry_missed_refresh = true;
  const int before = GameRun(load, false).screen_changes;
  std::printf("one held flip: %d changes of time on screen, %d with the lateness carried\n", now, before);
  return now <= 4 && before >= 8;
}

// The same flip with a frame in line for the screen afterwards: two seconds later the
// latency is back to what it is without the flip, at the cost of no more changes of
// time on screen than one extra step.
bool TestHeldFlipQueueDrains() {
  bool pass = true;
  for (const int hz : {60, 120}) {
    GameLoad load;
    load.cap = load.refresh_hz = hz;
    load.gpu_ms = hz == 60 ? 12.5 : 7;
    load.update_ms = hz == 60 ? 9 : 4;
    load.render_ms = hz == 60 ? 4 : 2;
    load.held_flip_frame = 1000;  // never reached below
    load.present_blocks = true;
    const GameResult without = GameRun(load, false);
    load.held_flip_ms = 88;
    const GameResult held = GameRun(load, false);
    std::printf("%d/%d, one held flip: latency %.1f ms two seconds on, %.1f without it, %d changes\n",
                hz, hz, held.settled, without.settled, held.screen_changes);
    pass &= std::abs(held.settled - without.settled) < 1 && held.screen_changes <= 4;
  }
  return pass;
}

// A screen that is a refresh later than planned for good (a composed window) costs one
// refresh, once. A frame now and then, or frames that are not ready, cost nothing. A line
// that comes back soon has to stand twice as long before it costs another.
bool TestQueueDrainGivesUpOnce() {
  const int64_t refresh = kFrequency / 60;
  const double refresh_ms = static_cast<double>(refresh) / kTicksPerMs;
  // behind: refreshes each frame arrives behind its target; every: which frames do, or
  // with `burst`, that many in a row and then ten on time.
  // -1: a step other than the limit's own, or the one refresh longer, was taken.
  const auto given = [&](int behind, int every, bool not_ready, bool drain, int cap = 60, int burst = 0) {
    const int64_t period = refresh * (60 / cap);
    rules::Plan plan;
    plan.latency = 20 * kTicksPerMs;
    int count = 0;
    int64_t last = 0;
    for (int i = 0; i < 1000; ++i) {
      const int64_t now = kFrequency + i * period;
      if (i) {
        if (not_ready && i % 10 == 0) rules::NoteNotReady(plan);
        const bool late = burst ? i % (burst + 10) < burst : i % every == 0;
        rules::NoteShown(plan, plan.target, 0, late ? behind * refresh_ms : 0, kTicksPerMs, drain);
      }
      const int64_t step = rules::AdvanceRefresh(plan, now, period, kTicksPerMs, refresh, kFrequency);
      const bool gave = plan.queue_target != last;
      if (i && step != period + (gave ? refresh : 0)) return -1;
      if (gave) ++count;
      last = plan.queue_target;
    }
    return count;
  };
  return given(1, 1, false, true) == 1 && given(1, 1, false, true, 30) == 1 && given(2, 1, false, true) == 1 && given(1, 20, false, true) == 0 &&
         given(1, 1, true, true) == 0 && given(1, 1, false, false) == 0 && given(5, 1, false, true) == 0 &&
         given(1, 1, false, true, 60, 40) == 1 && given(1, 1, false, true, 60, 70) == 2;
}

// Only a limit of whole refreshes drops the lateness.
bool TestWhichLimitsDropTheCarry() {
  const int64_t refresh = kFrequency / 60;
  for (const auto& [cap, whole] : {std::pair{60, true}, {30, true}, {50, false}, {45, false}, {1000, true}}) {
    rules::Plan plan;
    plan.latency = 20 * kTicksPerMs;
    rules::AdvanceRefresh(plan, kFrequency, kFrequency / cap, kTicksPerMs, refresh, kFrequency);
    if (rules::DropsCarry(plan, false) != whole || rules::DropsCarry(plan, true)) return false;
    rules::AdvanceRefresh(plan, kFrequency + refresh, kFrequency / cap, kTicksPerMs, refresh, 0);
    if (rules::DropsCarry(plan, false)) return false;
  }
  return true;
}

bool TestSteadyPacingUnchanged() {
  int compared = 0;
  for (const int cap : {30, 60, 90, 120, 0})
    for (const int percent : {50, 80, 95})
      for (const bool low : {true, false})
        for (const bool vsync : {false, true}) {
          if (vsync && !cap) continue;
          GameLoad load;
          load.cap = cap;
          load.refresh_hz = vsync ? std::max(cap, 60) : 0;
          const double frame = cap ? 1000.0 / cap : 10.0;
          load.gpu_ms = frame * percent / 100;
          load.update_ms = std::min(5.0, frame / 2);
          load.render_ms = std::min(8.0, frame * 0.6);
          load.low_latency = low;
          const GameResult old = GameRun(load, true);
          // The first frame is handed over before any clock read can be missed.
          if (old.untimed_ever) continue;
          const GameResult now = GameRun(load, false);
          if (old.latency != now.latency || old.intervals != now.intervals) return false;
          ++compared;
        }
  std::printf("%d steady loads run the same with both rules\n", compared);
  return compared >= 36;
}

// At a limit the driver's wait only lowers the delay while submitted work is still
// queued at the GPU; the pacer's own hold keeps it from there once the queue sits
// behind the hold. A frame that goes out early is one thing that moves the queue,
// so the old rule's delay could be shorter by chance. Check that the fix never
// does worse than the driver's wait switched off, and print all three.
bool TestLowLatencyNeverWorse() {
  struct Case { int cap; int percent; };
  bool pass = true;
  for (const Case c : {Case{30, 95}, Case{60, 95}, Case{120, 80}, Case{120, 95}})
    for (const double stall : {0.0, 60.0, 200.0}) {
      GameLoad load;
      load.cap = c.cap;
      load.gpu_ms = 10.0 * c.percent / c.cap;
      load.update_ms = std::min(5.0, 500.0 / c.cap);
      load.render_ms = c.cap == 120 ? 1.4 : 8.0;
      load.start_ms = stall;
      const GameResult old = GameRun(load, true);
      const GameResult now = GameRun(load, false);
      load.low_latency = false;
      const GameResult off = GameRun(load, false);
      std::printf("cap %d, GPU %d%%, %.0f ms frame first: input to screen %.1f ms before, %.1f now, "
                  "%.1f with low latency off\n",
                  c.cap, c.percent, stall, old.input, now.input, off.input);
      pass &= now.input <= off.input + 0.05;
    }
  return pass;
}

bool TestFrameTarget() {
  rules::FrameTarget<PresentTarget> frame;
  if (frame.TakeAtSwap().Qpc() != 0) return false;
  frame.HandOver({1234, true});
  const PresentTarget taken = frame.TakeAtSwap();
  // A second swap of no new frame is not held to the first one's time.
  return taken.Qpc() == 1234 && taken.SkippedRefresh() && frame.TakeAtSwap().Qpc() == 0;
}

// --table: every limit, load and screen with the old rule and the new one.
// "Unpaced" counts the swaps the old rule gave no time, over the whole run;
// where there were none, the two rules are the same run.
void PrintTable() {
  std::puts("| FPS limit | V-Sync | GPU load | low latency | render thread ms | unpaced before "
            "| latency ms before | after | input to screen ms before | after | uneven % before | after | ms between presents before | after |");
  std::puts("| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |");
  struct Screen { int cap, refresh; };
  for (const Screen screen : {Screen{30, 0}, Screen{60, 0}, Screen{90, 0}, Screen{120, 0}, Screen{0, 0},
                              Screen{30, 60}, Screen{60, 60}, Screen{90, 90}, Screen{120, 120}, Screen{59, 60}})
    for (const int percent : {50, 80, 95})
      for (const bool low : {true, false})
        for (const double render : {1.4, 8.0}) {
          GameLoad load;
          load.cap = screen.cap;
          load.refresh_hz = screen.refresh;
          const double frame = screen.cap ? 1000.0 / screen.cap : 10.0;
          load.gpu_ms = frame * percent / 100;
          load.update_ms = std::min(5.0, frame / 2);
          load.render_ms = std::min(render, frame * 0.6);
          load.low_latency = low;
          const GameResult old = GameRun(load, true);
          const GameResult now = GameRun(load, false);
          std::printf("| %s | %s | %d%% | %s | %.1f | %d | %.1f | %.1f | %.1f | %.1f | %.0f | %.0f | %.1f to %.1f | %.1f to %.1f |\n",
                      screen.cap ? std::to_string(screen.cap).c_str() : "none",
                      screen.refresh ? std::to_string(screen.refresh).c_str() : "off", percent,
                      low ? "on" : "off", load.render_ms, old.untimed_ever, old.latency, now.latency,
                      old.input, now.input,
                      100.0 * old.uneven / old.frames, 100.0 * now.uneven / now.frames, old.shortest,
                      old.longest, now.shortest, now.longest);
        }
}
}  // namespace

int main(int argc, char** argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--table") {
    PrintTable();
    return 0;
  }
  const bool recover = argc != 2 || std::string_view(argv[1]) != "--legacy";
  const auto check = [](const char* name, bool pass) {
    std::printf("%s: %s\n", name, pass ? "pass" : "FAIL");
    return pass;
  };
  // Exercise sustained display feedback in the range seen during holds, then at a higher load.
  bool pass = check("startup recovers with 8 ms display feedback", TestStartup(recover, 8.0));
  pass &= check("cap ownership follows missing and restored presents", TestMissingPresents());
  pass &= check("a replay lasts as long as its race at any limit", TestReplayKeepsItsRecordedTime());
  pass &= check("vendor limiters stand aside in a replay", TestReplayVendorLimit());
  pass &= check("one dropped guest present keeps the plan", TestTransientPresentDrop());
  pass &= check("present attempt records guest surface loss", TestPresentAttemptScope());
  pass &= check("completed present attempt records nothing", TestPresentGuardDone());
  pass &= check("present attempt default records a skipped frame", TestPresentGuardDefault());
  pass &= check("reset clears the skipped-present streak", TestPresentGuardReset());
  pass &= check("far-ahead targets reanchor", TestAheadPlanRecovers());
  pass &= check("low caps hold without reanchoring", TestHorizonSteady());
  pass &= check("one skipped hold keeps the plan", TestHorizonSingleSkip());
  pass &= check("burst of skipped holds recovers", TestHorizonBurstRecovers());
  pass &= check("fractional refresh cadence preserves its mean", TestFractionalCadence());
  pass &= check("a limit near the screen's rate follows the screen", TestLimitFollowsScreen());
  pass &= check("unmeasured phase uses the free plan without drift ticks", TestNoStatistics());
  pass &= check("refresh measurement rejects game-paced VRR", TestMeasuredPeriodBounds());
  pass &= check("planner marks only a displaced blank near refresh rate", TestRecoveryMark());
  pass &= check("only marked recovery consumes carry", TestMarkedRecovery());
  pass &= check("60 on 90 retains fractional spacing after a miss", TestFractionalMiss(90, 60));
  pass &= check("80 on 90 retains fractional spacing after a miss", TestFractionalMiss(90, 80));
  pass &= check("100 on 144 retains fractional spacing after a miss", TestFractionalMiss(144, 100));
  pass &= check("120 on 144 retains fractional spacing after a miss", TestFractionalMiss(144, 120));
  pass &= check("refresh carry recovers after a stall", TestRefreshCarryRecovery());
  pass &= check("one held flip costs one miss", TestHeldFlipCostsItself());
  pass &= check("only whole refreshes drop the carried lateness", TestWhichLimitsDropTheCarry());
  pass &= check("the line at the screen drains after one held flip", TestHeldFlipQueueDrains());
  pass &= check("the drain gives up one refresh, once", TestQueueDrainGivesUpOnce());
  pass &= check("measured fractional refresh stays aligned", TestRefreshMeasuredPhase());
  pass &= check("stale display statistics cannot anchor the phase", TestStaleDisplayStatistics());
  pass &= check("late frame and live cap recover", TestRefreshLateAndLiveCap());
  pass &= check("refresh boundaries, missed refresh and mode change", TestRefreshPlanning());
  pass &= check("carry survives period updates but resets on mode change", TestRefreshCarryMode());
  pass &= check("refresh deadlines retain missed periods", TestRefreshDeadline());
  pass &= check("deadline holds frames at 10 ms; unheld control fails",
                TestPresentDeadline(true) && !TestPresentDeadline(false));
  pass &= check("platform clock waits until the deadline", TestPlatformClockWait());
  pass &= check("display refresh cache follows mode and monitor changes", TestRefreshPollCache());
  pass &= check("pacing eligibility and frame ownership", TestWanted());
  pass &= check("startup recovers with 12 ms display feedback", TestStartup(recover, 12.0));
  pass &= check("readiness excludes only the previous deadline wait", TestReadinessFeedback());
  pass &= check("latency covers 16 ms of work", TestSlowWork(8));
  pass &= check("latency covers 20 ms of work", TestSlowWork(10));
  bool cadence = true;
  for (int hz : {60, 144})
    for (int work : {15, 17, 18, 20, 25})
      for (bool jitter : {false, true})
        for (auto path : {DisplayPath::Phase, DisplayPath::Interval, DisplayPath::Vulkan})
          cadence &= DisplayRun(hz, work, jitter, path);
  pass &= check("stable phase tracks scanout under CPU load", cadence);
  for (unsigned delays : {1u, 2u, 3u})
    pass &= check("delayed flips do not stall later frames", DisplayRun(60, 15, false, DisplayPath::Phase, false, delays));
  std::puts("Control with one delayed flip");
  pass &= check("a missed display interval is detected", !DisplayRun(60, 20, false, DisplayPath::Phase, true));
  pass &= check("a swap takes its frame's time once", TestFrameTarget());
  pass &= check("a swap before the next clock read keeps even presents", TestSwapBeforeClockRead());
  pass &= check("steady pacing does not change", TestSteadyPacingUnchanged());
  pass &= check("the low latency wait never adds delay", TestLowLatencyNeverWorse());
  return pass ? 0 : 1;
}
