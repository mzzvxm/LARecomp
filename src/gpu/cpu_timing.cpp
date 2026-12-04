#include "cpu_timing.h"

#include "cpu_timing_accounts.h"

#include <algorithm>
#include <array>
#include <format>
#include <string>
#include <rex/logging/log_category.h>

#include "cycles.h"
#include "settings/generated/settings_gpu.h"
#include "thread_load.h"

namespace mcla::gpu::cpu_timing {
namespace detail {

constexpr uint64_t kFirstUseRadius = 5;

struct State {
  explicit State(ThreadLoad& thread_load) : load(thread_load) {}

  Accounts accounts;
  FrameWindow window;
  ThreadLoad& load;
  uint64_t busy_start = 0;
  uint64_t busy_last = 0;
  std::array<uint64_t, kWindowFrames> busy_samples{};
  struct TraceSample {
    uint64_t frame = 0;
    uint64_t busy = 0;
    uint64_t interval = 0;
  };
  std::array<TraceSample, 2 * kFirstUseRadius + 1> recent{};
  uint64_t previous_frame_end = 0;
  uint64_t first_body_frame = 0;
  bool body_draw_pending = false;
  double overhead_ticks = 0;
};
thread_local State* g_state = nullptr;

// Subtract recorded GPU waits. This is elapsed host time and still includes unscheduled time.
uint64_t Clock(const State& state) {
  return cycles::Now() - state.load.gpu_wait_total();
}

bool Begin(Section section) {
  if (State* state = g_state) {
    state->accounts.Enter(section, Clock(*state));
    return true;
  }
  return false;
}

void End() {
  if (State* state = g_state) {
    state->accounts.Exit(Clock(*state));
  }
}

}  // namespace detail
namespace {

void ReadSetting() {
  const bool want = larecomp::settings::mcla_gpu_cpu_timing.Get();
  if (want == (detail::g_state != nullptr)) {
    return;
  }
  if (!want) {
    EndSession();
    return;
  }

  auto* state = new detail::State(CurrentThreadLoad());
  detail::g_state = state;
  detail::g_on.store(true, std::memory_order_relaxed);
  constexpr int kRuns = 4096;
  const uint64_t start = cycles::Now();
  for (int i = 0; i < kRuns; ++i) {
    const Scope scope(Section::kEncode);
  }
  state->overhead_ticks = double(cycles::Now() - start) / kRuns;
  state->accounts.Take();
  state->busy_start = state->load.busy_clock();
  state->busy_last = state->busy_start;
}

}  // namespace

void BeginSession() { ReadSetting(); }

void NoteCarBodyDraw() {
  if (detail::State* state = detail::g_state; state && state->first_body_frame == 0) {
    state->body_draw_pending = true;
  }
}

void FinishFrame(uint64_t guest_frames) {
  if (detail::State* state = detail::g_state) {
    const uint64_t now = state->load.busy_clock();
    const uint64_t busy_sample = now > state->busy_last ? now - state->busy_last : 0;
    if (state->first_body_frame == 0 || guest_frames <= state->first_body_frame + detail::kFirstUseRadius) {
      const uint64_t frame_end = cycles::Now();
      const uint64_t interval = state->previous_frame_end && frame_end > state->previous_frame_end
                                    ? frame_end - state->previous_frame_end : 0;
      state->previous_frame_end = frame_end;
      state->recent[guest_frames % state->recent.size()] = {guest_frames, busy_sample, interval};
      if (state->body_draw_pending) {
        state->first_body_frame = guest_frames;
        state->body_draw_pending = false;
      }
      if (state->first_body_frame != 0 && guest_frames == state->first_body_frame + detail::kFirstUseRadius) {
        std::string trace;
        const double tick_ms = cycles::NsPerCycle() / 1e6;
        const uint64_t start = guest_frames > 2 * detail::kFirstUseRadius ? guest_frames - 2 * detail::kFirstUseRadius : 1;
        for (uint64_t frame = start; frame <= guest_frames; ++frame) {
          const auto& sample = state->recent[frame % state->recent.size()];
          if (sample.frame == frame) {
            trace += std::format(" {:+d}={:.4f}/{:.4f}", int64_t(frame) - int64_t(state->first_body_frame),
                                 double(sample.busy) * tick_ms, double(sample.interval) * tick_ms);
          }
        }
        REXLOG_INFO("[gpu] first measured car body shadow draw in frame {}: render thread busy/frame interval ms by offset:{}",
                    state->first_body_frame, trace);
      }
    }
    if (state->window.count() < kWindowFrames) {
      state->busy_samples[state->window.count()] = busy_sample;
    }
    state->busy_last = now;
    state->window.Add(state->accounts.Take());
    if (guest_frames % kWindowFrames == 0) {
      const uint64_t busy = now > state->busy_start ? now - state->busy_start : 0;
      if (state->window.count() == kWindowFrames) {
        auto begin = state->busy_samples.begin();
        auto p50 = begin + (kWindowFrames * 50 - 1) / 100;
        auto p95 = begin + (kWindowFrames * 95 - 1) / 100;
        std::nth_element(begin, p95, state->busy_samples.end());
        std::nth_element(begin, p50, p95);
        const auto p95_sections = state->window.P95();
        const auto p50_sections = state->window.P50();
        REXLOG_INFO("[gpu] scene (interval): render thread busy p95 {:.4f} ms/frame | render thread busy p50 {:.4f} ms/frame | {}",
                    double(*p95) * cycles::NsPerCycle() / 1e6,
                    double(*p50) * cycles::NsPerCycle() / 1e6,
                    Summary(state->window.totals(), kWindowFrames, cycles::NsPerCycle(), busy,
                            state->overhead_ticks, p95_sections, p50_sections));
      }
      state->window.Reset();
      state->busy_start = state->load.busy_clock();
    }
  }
  ReadSetting();
}

void EndSession() {
  detail::g_on.store(false, std::memory_order_relaxed);
  delete detail::g_state;
  detail::g_state = nullptr;
}

}  // namespace mcla::gpu::cpu_timing
