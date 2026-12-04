#include "frame_pacing_rules.h"
#include "gpu/gpu.h"
#include "gpu/present_schedule.h"

#include <algorithm>
#include <cstdio>
#include <deque>
#include <string_view>

namespace {
namespace rules = mc::pacing::rules;
using namespace mcla::gpu;

constexpr int64_t kTicksPerMs = 10'000;
constexpr int64_t kFrequency = 1000 * kTicksPerMs;
constexpr int64_t kSubmitTail = kTicksPerMs / 2;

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

struct Startup {
  bool capped = false;
  double final_latency = 0;
  double final_step = 0;
  int capped_tail = 0;
};

// The guest overlaps its next update with the renderer and cannot hand it
// over until the previous swap returns. The render thread has one held image.
Startup Simulate(int64_t guest_work, int64_t render_work, bool startup_pause, bool recover, double display_ms) {
  constexpr int kFrames = 2400;
  constexpr int kTailFrames = 400;
  rules::Plan plan;
  PresentSchedule schedule;
  std::deque<PresentReportAt> reports;
  int64_t start = 100 * kTicksPerMs;
  int64_t previous_release = 0;
  int64_t previous_ready = 0;
  int64_t previous_due = 0;
  Startup result;
  for (int frame = 0; frame < kFrames; ++frame) {
    rules::Update(plan, start, kTicksPerMs, [&] {
      while (!reports.empty() && reports.front().shown <= start) {
        const auto report = reports.front();
        reports.pop_front();
        const int64_t update = rules::StartOf(plan, report.target);
        if (update != 0) {
          rules::NoteReady(plan, static_cast<double>(report.target + report.late - update) / kTicksPerMs);
        }
        rules::NoteScreen(plan, display_ms);
      }
    }, [] { return kTicksPerMs; });

    const int64_t pause = frame == 0 && startup_pause ? 116 * kTicksPerMs - guest_work - render_work : 0;
    const int64_t handover = std::max(start + guest_work + pause, previous_release);
    const int64_t prepared = std::max(handover, previous_ready) + render_work - kSubmitTail;
    const int64_t wait_end = std::max(prepared, previous_due);
    const int64_t ready = wait_end + kSubmitTail;
    const int64_t wait = recover ? DeadlineWaitTicks(prepared, wait_end, previous_due) : 0;
    const int64_t due = schedule.Due(plan.target, ready, kFrequency);
    reports.push_back({std::max(ready, due), plan.target, ReadinessLateness(plan.target, ready, wait)});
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
}  // namespace

int main(int argc, char** argv) {
  const bool recover = argc != 2 || std::string_view(argv[1]) != "--legacy";
  const auto check = [](const char* name, bool pass) {
    std::printf("%s: %s\n", name, pass ? "pass" : "FAIL");
    return pass;
  };
  // Exercise sustained display feedback in the range seen during holds, then at a higher load.
  bool pass = check("startup recovers with 8 ms display feedback", TestStartup(recover, 8.0));
  pass &= check("startup recovers with 12 ms display feedback", TestStartup(recover, 12.0));
  pass &= check("readiness excludes only the previous deadline wait", TestReadinessFeedback());
  pass &= check("latency covers 16 ms of work", TestSlowWork(8));
  pass &= check("latency covers 20 ms of work", TestSlowWork(10));
  return pass ? 0 : 1;
}
