#pragma once
// ===========================================================================
// MCLA GPU renderer -- scheduled presents (gpu.h SetNextPresentTarget)
// ===========================================================================
// The frame pacer (mc_engine/hooks/frame_pacing.cpp) gives each guest frame
// the time it is due on screen. The render thread presents it then -- after
// the frame's GPU work is submitted. The render loop can record the next
// frame during the hold. If that frame reaches its swap first, the renderer
// waits for the held image's deadline before presenting it. Readiness feedback
// leaves out that wait. Display statistics still measure the actual present.
//
// A frame that is ready only after its time goes out at once, late. The frames
// after it then keep that lateness instead of returning to their times at
// once: returning would show the next frame's step in less time than it was
// simulated with, a jump ahead right after the stall. The carried lateness
// fades by a fraction of a millisecond a frame, which shows the next frames a
// little faster than they were simulated -- about 1.5% at 100 FPS, for half a
// second -- instead.
//
// Times are QPC ticks on Windows and steady-clock nanoseconds elsewhere.
// Vulkan does not provide on-screen frame statistics.
//
// Threading: WaitUntilQpc and PresentSchedule on the render thread; the
// reports (gpu.h TakePresentReports) are read by any one thread.
// ===========================================================================

#include <algorithm>
#include <cstdint>
#include <string>

namespace mcla::gpu {

int64_t QpcNow();
int64_t QpcFrequency();

constexpr int64_t RefreshPeriodFromRate(int64_t frequency, uint32_t numerator, uint32_t denominator) {
  return frequency > 0 && numerator && denominator
             ? int64_t((uint64_t(frequency) * denominator + numerator / 2) / numerator) : 0;
}

// Published by the render thread for the update-thread planner. A zero phase
// means that display statistics are unavailable (including Vulkan).
void SetPacingRefresh(uint32_t hz, int64_t nominal_period = 0);
uint32_t PacingRefresh();
uint32_t PacingRefreshMode();
int64_t PacingRefreshPhase(int64_t now);
int64_t PacingRefreshPeriod(int64_t now);

// Derive the display period from a span of refresh counts and timestamps.
struct RefreshMeasurement {
  uint32_t mode = 0;
  uint32_t count = 0;
  int64_t time = 0;
  int64_t period = 0;
  int64_t Observe(uint32_t hz, uint32_t refresh_count, int64_t qpc, int64_t frequency,
                  int64_t nominal_period = 0) {
    if (!hz || qpc <= 0) { *this = {}; return 0; }
    if (mode != hz || !time || qpc < time || qpc - time > 2 * frequency) {
      mode = hz; count = refresh_count; time = qpc; period = 0; return 0;
    }
    const uint32_t elapsed = refresh_count - count;
    if (elapsed >= 30 && elapsed < 10000) {
      const int64_t measured = (qpc - time + elapsed / 2) / elapsed;
      const int64_t nominal = nominal_period > 0 ? nominal_period : frequency / hz;
      period = measured >= nominal * 97 / 100 && measured <= nominal * 103 / 100 ? measured : 0;
      count = refresh_count; time = qpc;
    } else if (elapsed >= 10000) {
      count = refresh_count; time = qpc; period = 0;
    }
    return period;
  }
};

// Returns once QpcNow() >= target: a high-resolution waitable timer to a little
// before, then a spin for the rest.
void WaitUntilQpc(int64_t target);

// Blocks to the same deadline. Returns true if the Windows wake event interrupted the wait.
bool BlockUntilQpc(int64_t target, void* wake_event = nullptr);

// Count only time inside the previous frame's hold, up to its deadline.
constexpr int64_t DeadlineWaitTicks(int64_t begin, int64_t end, int64_t deadline) {
  return std::max<int64_t>(0, std::min(end, deadline) - begin);
}

constexpr int64_t ReadinessLateness(int64_t target, int64_t ready, int64_t prior_deadline_wait) {
  return ready - target - prior_deadline_wait;
}

class PresentSchedule {
 public:
  // A scheduled guest frame, submitted and ready at `ready`, planned for
  // `target`: when to present it -- its target plus the lateness carried from
  // late frames before it -- or 0 for at once (late even so, or a time too far
  // away to be a frame's).
  int64_t Due(int64_t target, int64_t ready, int64_t frequency = QpcFrequency(),
              int64_t refresh_period = 0, uint32_t refresh_mode = 0, bool skipped_refresh = false);
  // After the swap chain's present of a scheduled guest frame: its present
  // count (GetLastPresentCount; 0 without one), its plan, the time it was held
  // to (`due`, 0 = none) and the time it was ready (submitted, before any hold).
  // `prior_deadline_wait` is time inside this frame's present spent holding its predecessor.
  void NotePresented(uint32_t present_count, int64_t target, int64_t due, int64_t ready,
                     int64_t prior_deadline_wait);
  // The presentation's frame statistics: the newest present on screen and the
  // QPC time it went out. Reports that frame's lateness when it was scheduled.
  void NoteOnScreen(uint32_t on_screen_present, int64_t on_screen_qpc, uint32_t sync_refresh);
  // One line for the renderer's stats: what the presents came to since the
  // last call. Empty when nothing was scheduled.
  std::string TakeSummary();

 private:
  struct Entry {
    uint32_t present_count = 0;
    int64_t target = 0;
    int64_t due = 0;
    int64_t ready = 0;
  };
  static constexpr uint32_t kEntries = 64;
  Entry entries_[kEntries] = {};
  uint32_t last_on_screen_ = 0;
  int64_t last_on_screen_qpc_ = 0;
  RefreshMeasurement refresh_measurement_;
  uint32_t refresh_measurement_mode_ = 0;
  int64_t flip_delay_ = -1;  // learned present-to-screen delay of a frame on time; -1 = none yet
  int64_t carry_ = 0;        // lateness carried from late frames
  int64_t last_target_ = 0;
  int64_t refresh_period_ = 0;
  uint64_t refresh_mode_ = 0;

  struct Stats {
    uint64_t frames = 0;
    uint64_t held = 0;
    int64_t hold_total = 0;
    int64_t hold_worst = 0;
    uint64_t late = 0;           // ready after their time
    int64_t late_worst = 0;
    int64_t carry_worst = 0;
    uint64_t on_screen = 0;      // frames the statistics named
    uint64_t on_screen_late = 0;  // on screen more than half a millisecond past the hold
    int64_t on_screen_worst = 0;
  };
  Stats stats_;
};

// A report for gpu.h TakePresentReports (render thread; dropped when the
// reader has fallen 256 behind).
void PushPresentReport(int64_t target, int64_t late, bool on_screen, int64_t planned = 0,
                       int64_t behind = 0);

}  // namespace mcla::gpu
