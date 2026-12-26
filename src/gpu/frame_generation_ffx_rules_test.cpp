#include "frame_generation_ffx_rules.h"
#include "display_refresh_rules.h"
#include <algorithm>
#include <cstdio>
#include <initializer_list>

using namespace mcla::gpu::ffx_fg;

int main() {
  int window_reads = 0, chain_reads = 0;
  const auto window = [&] { ++window_reads; return 60u; };
  const auto chain = [&] { ++chain_reads; return 240u; };
  if (mcla::gpu::FrameGenerationRefresh(true, window, chain) != 240 ||
      mcla::gpu::FrameGenerationRefresh(false, window, chain) != 60 ||
      window_reads != 1 || chain_reads != 1 ||
      mcla::gpu::FrameGenerationRefresh(true, window, [] { return 0u; }) != 0) {
    std::fputs("frame generation read the wrong display refresh source\n", stderr);
    return 1;
  }
  struct Header { Header* pNext = nullptr; } create, version, backend, override_id;
  override_id.pNext = &create;
  LinkDescriptors(create, version, backend, override_id);
  if (create.pNext != &version || version.pNext != &backend || backend.pNext != &override_id ||
      override_id.pNext) {
    std::fputs("frame generation descriptor order is wrong\n", stderr);
    return 1;
  }
  const auto failed_present = [](bool* ok) { *ok = false; return 100; };
  const auto linux_pair = PresentPair<false>(true, 40, 80, failed_present);
  const auto windows_pair = PresentPair<true>(true, 40, 80, failed_present);
  if (linux_pair.real_due != 80 || linux_pair.count_generated ||
      windows_pair.real_due != 140 || windows_pair.count_generated ||
      RealPresentTiming(false, true, 100, 40, 80).count_generated ||
      RealPresentTiming(true, true, 100, 40, 80).real_due != 140 ||
      RealPresentTiming(true, true, 0, 40, 80).real_due != 80) {
    std::fputs("frame generation deadline or generated count is wrong\n", stderr);
    return 1;
  }
  // The pace, frame after frame: the render thread's frame costs `cpu`, the GPU's `gpu`, and the
  // pacer spends two delays and `overhead` on a pair. Where the pacer is the slower, the next frame
  // is already drawn when it gets there; otherwise it waits for it from its real present on.
  // Starting from `delay`, what the delay comes to.
  const auto settle = [](int64_t cpu, int64_t gpu, int64_t overhead, int64_t delay) {
    for (int frame = 0; frame < 200; ++frame) {
      const int64_t pair = 2 * delay + overhead;
      const int64_t apart = std::max({cpu, gpu, pair});
      const int64_t fence_wait = pair < gpu ? gpu - delay - overhead : 0;
      delay = std::max<int64_t>(PacingGap(apart, apart - cpu, fence_wait) / 2 - 100, 0);
    }
    return delay;
  };
  // The runaway the slot wait is left out for: 116 frames a second to draw at 240 Hz, a pacer that
  // costs 1 ms a pair beside its delays, and a delay left long by a stall.
  if (settle(8'600, 5'000, 1'000, 20'000) != 4'200) {
    std::fputs("the pacer's own slot waits feed its pace again\n", stderr);
    return 1;
  }
  // The GPU is the limit: 50 ms a frame, 35 of them waited for a slot. The presents are half of the
  // real frame apart, not half of what is left without the wait.
  if (settle(15'000, 50'000, 100, 7'000) != 24'900) {
    std::fputs("a GPU-bound frame is paced too close\n", stderr);
    return 1;
  }
  if (PacingGap(40'000, 10'000, kFenceReadyUs - 1) != 30'000 ||
      PacingGap(40'000, 10'000, kFenceReadyUs) != 40'000) {
    std::fputs("the frame fence threshold is wrong\n", stderr);
    return 1;
  }
  if (PacingGap(40'000, 10'000, 100, 20'000) != 40'000 || PacingGap(40'000, 10'000, 100, 100) != 30'000) {
    std::fputs("the wait for the second image is not counted with the fence's\n", stderr);
    return 1;
  }
  SecondImage second;
  for (uint32_t pair = 1; pair < SecondImage::kMissedLimit; ++pair) second.Note(7, true);
  second.Note(7, false);  // one that came: the run starts again
  bool early = false;
  for (uint32_t pair = 1; pair < SecondImage::kMissedLimit; ++pair) early |= second.Note(7, true);
  if (early || !second.Wanted(7)) {
    std::fputs("a second image was given up on too soon\n", stderr);
    return 1;
  }
  if (!second.Note(7, true) || second.Wanted(7) || second.Note(7, true) || second.Note(7, false) ||
      second.Wanted(7)) {
    std::fputs("a second image that never comes is still asked for, or said twice\n", stderr);
    return 1;
  }
  if (!second.Wanted(8) || second.Note(8, true) || !second.Wanted(8)) {
    std::fputs("a new swap chain does not ask for a second image again\n", stderr);
    return 1;
  }
  using namespace std::chrono_literals;
  struct Limit { PacerWait kind; std::chrono::seconds limit; const char* name; };
  for (const Limit test : {Limit{PacerWait::kAcquire, 1s, "acquire"},
                           Limit{PacerWait::kFrameFence, 1s, "frame fence"},
                           Limit{PacerWait::kCopyFence, 1s, "copy fence"},
                           Limit{PacerWait::kDrainFence, 1s, "drain fence"},
                           Limit{PacerWait::kPause, 5s, "pause"},
                           Limit{PacerWait::kRetainedStop, 2s, "retained stop"},
                           Limit{PacerWait::kStop, 3s, "stop"}}) {
    bool real_only = false;
    auto clock = 0ms;
    const bool ready = WaitOrFallBack(test.kind, [&](auto timeout) {
      clock += timeout;
      return false;
    }, [&] { real_only = true; });
    if (ready || !real_only || clock != test.limit ||
        WaitExpired(test.kind, 0ms, clock - 1ms) || !WaitExpired(test.kind, 0ms, clock)) {
      std::fprintf(stderr, "frame generation %s wait did not fall back at its bound\n", test.name);
      return 1;
    }
  }
  const auto check = [](bool passed, const char* name) {
    if (!passed) std::fprintf(stderr, "frame generation recovery: %s\n", name);
    return passed;
  };
  int logs = 0;
  bool hdr_pending = true;
  const auto begin = [&] { ++logs; hdr_pending = false; };
  for (int frame = 0; frame < 8; ++frame) BeginParkedSwitch(false, begin);
  if (!check(logs == 0 && hdr_pending && BeginParkedSwitch(true, begin) && logs == 1 && !hdr_pending,
             "deferred switch logged or consumed HDR before parking")) return 1;

  std::atomic<bool> timeout{false};
  const bool marked = MarkPacerTimeout(false, timeout);
  if (!check(marked && PacerStopPending(timeout, true, true) &&
                 !PacerStopPending(timeout, true, false) &&
                 !PacerStopPending(timeout, false, true) && !PacerStopPending(false, true, true),
             "a timed-out stop retried before the pacer exited or skipped a different wait")) return 1;
  timeout = false;
  PacerRecovery recovery;
  recovery.Update(true, true, true, false);
  if (!check(!MarkPacerTimeout(true, timeout) && !timeout && !recovery.CanGenerate(true, false),
             "hidden window timed out or generated frames")) return 1;
  recovery.Update(true, false, true, false);
  if (!check(!recovery.CanGenerate(false, false), "restore bypassed pending park")) return 1;
  recovery.Update(true, false, false, false);
  if (!check(recovery.CanGenerate(false, false), "restored window stayed paused")) return 1;

  const auto healthy = [](PacerRecovery& state, int64_t from, int64_t until) {
    for (auto now = from; now <= until; now += 500'000) state.RealPresent(true, now);
  };
  for (int incident = 1; incident <= 3; ++incident) {
    if (!check(MarkPacerTimeout(false, timeout) && !MarkPacerTimeout(false, timeout),
               "timeout logged twice")) return 1;
    if (!check(recovery.Update(true, false, true, timeout) == (incident == 3) &&
               !recovery.Update(true, false, true, timeout) && !recovery.CanGenerate(false, timeout),
               "timeout counted twice or frame generation continued")) return 1;
    timeout = false;
    recovery.Update(true, false, false, timeout);
    healthy(recovery, 0, 4'500'000);
    if (!check(!recovery.CanGenerate(false, false), "recovered before five seconds")) return 1;
    recovery.RealPresent(false, 4'750'000);
    healthy(recovery, 5'000'000, 6'000'000);
    if (!check(!recovery.CanGenerate(false, false), "failed real present kept recovery credit")) return 1;
    healthy(recovery, 7'000'000, 11'500'000);
    if (!check(!recovery.CanGenerate(false, false), "gap in real presents kept recovery credit")) return 1;
    recovery.RealPresent(true, 12'000'000);
    if (!check(!recovery.CanGenerate(false, true) && recovery.CanGenerate(false, false) == (incident < 3),
               "five-second recovery or three-timeout latch is wrong")) return 1;
    recovery.Update(true, true, false, false);
    recovery.Update(true, false, false, false);
    if (!check(!recovery.CanGenerate(false, false), "hidden time retained recovery credit")) return 1;
  }
  recovery.Update(false, false, true, true);
  recovery.Update(true, false, true, true);
  if (!check(!recovery.CanGenerate(false, true), "off/on bypassed outstanding timeout")) return 1;
  recovery.Update(true, false, false, false);
  if (!check(!recovery.Latched() && recovery.CanGenerate(false, false),
             "off/on did not reset timeout count")) return 1;
  std::puts("FidelityFX frame generation descriptor chain, timing, wait limits and recovery passed");
}
