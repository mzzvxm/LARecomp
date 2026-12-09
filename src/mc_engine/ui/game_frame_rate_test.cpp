// The F3 card's game frame rate (game_frame_rate.h) against hand-made histories. No game, no ImGui:
//   cmake --build <build dir> --target larecomp_game_frame_rate_test, then run it (exit 0 = passed).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>

// Keep the header usable after headers that define the Win32 macros.
#define min(a, b) win32_min_macro(a, b)
#define max(a, b) win32_max_macro(a, b)
#include "game_frame_rate.h"
#undef max
#undef min

namespace {

namespace gfr = mcla::ui::game_frame_rate;

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAIL %s\n", what);
  }
}

bool Near(double a, double b, double tolerance) { return std::fabs(a - b) <= tolerance; }

double CheckTrain(int hz, std::initializer_list<int> redraw_us) {
  gfr::Window window;
  constexpr double kEpochMs = 52'632'123.0;
  const double interval_ms = 1000.0 / hz;
  double max_error = 0.0;
  bool durations_ok = true;
  int64_t elapsed_us = 0;
  auto step = redraw_us.begin();
  while (elapsed_us < 12'000'000) {
    const double now_ms = kEpochMs + double(elapsed_us) / 1000.0;
    const uint64_t swaps = 900 + uint64_t(elapsed_us * hz / 1'000'000);
    const gfr::Rate rate = window.Observe(now_ms, swaps, interval_ms);
    if (elapsed_us >= 1'000'000) {
      max_error = (std::max)(max_error, std::fabs(rate.fps - hz));
      durations_ok &= rate.available && Near(rate.frame_ms, interval_ms, 1e-6);
    }
    elapsed_us += *step++;
    if (step == redraw_us.end()) step = redraw_us.begin();
  }
  Check(max_error <= 1.0, "steady train is within one frame/s at this redraw cadence");
  Check(durations_ok, "steady train displays the measured frame duration");
  return max_error;
}

}  // namespace

int main() {
  for (int hz : {60, 10}) {
    const double dense_error = CheckTrain(hz, {1000});
    const double jittered_error = CheckTrain(hz, {7000, 12000, 19500, 34500});
    const double sparse_error = CheckTrain(hz, {137000, 211000, 392000});
    const double long_gap_error = CheckTrain(hz, {1537000});
    std::printf("%d Hz train max FPS error: dense %.6f, jittered %.6f, sparse %.6f, long gap %.6f\n",
                hz, dense_error, jittered_error, sparse_error, long_gap_error);
  }

  // Opening or reopening takes a fresh baseline even when the guest has already been running.
  {
    gfr::Window window;
    Check(!window.Observe(0.0, 0, 0.0).available, "startup has no measured data");
    const auto first_swap = window.Observe(200.0, 1, 0.0);
    Check(first_swap.available && first_swap.fps == 5.0 && first_swap.frame_ms == 200.0,
          "the first swap counts before a swap-to-swap interval exists");
    window.Reset();
    Check(!window.Observe(5000.0, 300, 100.0).available, "reopening discards prior count and age");
    Check(!window.Observe(5250.0, 300, 100.0).available, "the old completed frame is only a baseline");
    const auto reopened_stall = window.Observe(6000.0, 300, 100.0);
    Check(reopened_stall.available && reopened_stall.fps == 0.0 && reopened_stall.frame_ms == 1000.0,
          "opening during a stall measures age from the first observation");
    window.Reset();
    window.Observe(7100.0, 400, 100.0);
    const auto after_open = window.Observe(7101.0, 401, 100.0);
    Check(after_open.available && after_open.fps == 10.0, "opening just before a swap avoids a rate spike");
  }

  // Several swaps can occur between snapshots. Only the latest interval is available to describe frame duration.
  {
    gfr::Window window;
    window.Observe(0.0, 900, 40.0);
    const auto short_last = window.Observe(500.0, 920, 5.0);
    const auto long_last = window.Observe(1000.0, 940, 180.0);
    Check(short_last.available && short_last.fps == 40.0 && short_last.frame_ms == 5.0,
          "a short latest interval does not overstate the observed rate");
    Check(long_last.available && long_last.fps == 40.0 && long_last.frame_ms == 180.0,
          "a long latest interval does not understate the observed rate");
    const auto split = window.Observe(1250.0, 955, 5.0);
    Check(split.available && split.fps == 45.0, "split the boundary count delta over measured elapsed time");
  }

  // Guest frames at roughly 8 FPS, with irregular intervals.
  {
    gfr::Window window;
    window.Observe(0.0, 0, 0.0);
    double elapsed_ms = 0.0;
    uint64_t swaps = 0;
    gfr::Rate rate;
    for (double interval : {97.0, 121.9, 122.0, 140.4, 93.6, 124.0, 125.1, 123.7, 123.2, 123.9}) {
      elapsed_ms += interval;
      rate = window.Observe(elapsed_ms, ++swaps, interval);
    }
    Check(rate.available && rate.fps > 7.0 && rate.fps < 9.5, "variable swap train reports roughly 8 FPS");
    Check(rate.frame_ms == 123.9, "the variable swap train displays the latest completed interval");
  }

  // A full second of 60 FPS followed by a 3.2 s open frame and a return to 60 FPS.
  {
    constexpr double interval = 1000.0 / 60.0;
    gfr::Window window;
    window.Observe(0.0, 0, 0.0);
    for (uint64_t frame = 1; frame <= 120; ++frame) window.Observe(double(frame) * 1000.0 / 60.0, frame, interval);
    const auto short_wait = window.Observe(2005.0, 120, interval);
    Check(short_wait.available && short_wait.frame_ms == interval, "a short wait keeps the completed duration");
    const auto early_stall = window.Observe(2250.0, 120, interval);
    Check(early_stall.available && Near(early_stall.fps, 45.0, 1.0) && early_stall.frame_ms == 250.0,
          "a 250 ms stall ages out roughly a quarter of a 60 FPS window");
    const auto nearly_expired = window.Observe(2999.0, 120, interval);
    Check(nearly_expired.available && nearly_expired.fps > 0.0 && nearly_expired.fps <= 1.0 &&
              nearly_expired.frame_ms == 999.0,
          "nearly expired history still reports the elapsed open frame");
    const auto expired = window.Observe(3000.0, 120, interval);
    Check(expired.available && expired.fps == 0.0 && expired.frame_ms == 1000.0,
          "exactly one second without progress reports 0 FPS");
    const auto stalled = window.Observe(5000.0, 120, interval);
    Check(stalled.available && stalled.fps == 0.0 && stalled.frame_ms == 3000.0,
          "three-second stall reports 0 FPS and 3000 ms");
    const auto resumed = window.Observe(5200.0, 121, 3200.0);
    Check(resumed.available && resumed.fps == 1.0 && resumed.frame_ms == 3200.0,
          "the long completed frame counts once on resume");
    gfr::Rate recovered;
    for (uint64_t frame = 1; frame <= 60; ++frame) {
      recovered = window.Observe(5200.0 + double(frame) * 1000.0 / 60.0, 121 + frame, interval);
    }
    Check(recovered.available && recovered.fps == 60.0 && recovered.frame_ms == interval,
          "a second of normal swaps recovers the rate and duration");
    std::printf("stall at 250, 1000 and 3000 ms: %.2f, %.2f and %.2f FPS\n",
                early_stall.fps, expired.fps, stalled.fps);
  }

  // Counter resets and a backward clock observation cannot borrow history from the preceding epoch.
  {
    gfr::Window window;
    window.Observe(0.0, 900, 100.0);
    window.Observe(100.0, 901, 100.0);
    Check(!window.Observe(200.0, 2, 100.0).available, "a lower counter starts a fresh epoch");
    const auto after_reset = window.Observe(300.0, 3, 100.0);
    Check(after_reset.available && after_reset.fps == 10.0, "rate after reset uses only new progress");
    Check(!window.Observe(250.0, 4, 100.0).available, "a backward clock observation starts a fresh epoch");
    Check(!window.Observe(250.0, 5, 100.0).available, "a same-time observation cannot divide by zero");
    const auto after_rollback = window.Observe(450.0, 6, 100.0);
    Check(after_rollback.available && after_rollback.fps == 10.0, "rate recovers after a same-time observation");
  }

  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
