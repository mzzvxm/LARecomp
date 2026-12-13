// Check of the render thread's wait for a guest pipeline a worker is making (pipeline_wait.h): when it hands
// the worker its priority, when it makes the pipeline itself, and that it never does either too early. A
// program of its own: it needs no renderer, no ReXGlue, no driver and no threads, and exits 0 when every
// check holds.
//
//   cmake --build <build dir> --target larecomp_pipeline_wait_test     (src/gpu/CMakeLists.txt)
//   <build dir>/src/gpu/larecomp_pipeline_wait_test

#include <cstdint>
#include <cstdio>
#include <string>

#include "pipeline_wait.h"

using namespace mcla::gpu::pipeline_wait;

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAILED: %s\n", what.c_str());
  }
}

Facts At(uint32_t ms, bool raised = false, bool known = true, bool may = true) {
  Facts f;
  f.waited_ms = ms;
  f.raised = raised;
  f.builder_known = known;
  f.may_make_here = may;
  return f;
}

void TestOrdinaryCompileIsLeftAlone() {
  // A guest pipeline costs 20 to 150 ms cold: nothing is raised or doubled for a wait that short.
  for (uint32_t ms = 0; ms < kRaiseAfterMs; ms += kSliceMs) {
    Check(Next(At(ms)) == Step::kKeepWaiting, "a wait of " + std::to_string(ms) + " ms just waits");
  }
  Check(kRaiseAfterMs > 20, "the raise is later than the shortest ordinary compile");
}

void TestRaiseThenMakeHere() {
  Check(Next(At(kRaiseAfterMs)) == Step::kRaise, "at kRaiseAfterMs the worker is raised");
  Check(Next(At(kRaiseAfterMs, true)) == Step::kKeepWaiting, "raised once: it waits on, no second raise");
  Check(Next(At(kMakeHereAfterMs - 1, true)) == Step::kKeepWaiting, "just before kMakeHereAfterMs it still waits");
  Check(Next(At(kMakeHereAfterMs, true)) == Step::kMakeHere, "at kMakeHereAfterMs the render thread makes it too");
  Check(kRaiseAfterMs < kMakeHereAfterMs, "the raise comes before the second compile");
  Check(kMakeHereAfterMs > 157, "a slow ordinary build (157 ms on the render thread in the 11-22 runs) is not doubled");
}

void TestTheFiveSecondWait() {
  // vkrt1-race-vulkan: one wait of 5363.8 ms. Walk it in slices as WaitForBuild does, with a worker that
  // stays starved until it is raised and then needs 100 ms: the wait ends at once after the raise, far under
  // the old 5.4 s, whichever of the two steps does it.
  uint32_t waited = 0;
  bool raised = false;
  bool made_here = false;
  uint32_t raised_at = 0;
  while (waited < 5364 && !made_here) {
    const Step step = Next(At(waited, raised));
    if (step == Step::kRaise) {
      raised = true;
      raised_at = waited;
    } else if (step == Step::kMakeHere) {
      made_here = true;
      break;
    }
    if (raised && waited >= raised_at + 100) {
      break;  // the raised worker finished its compile
    }
    waited += kSliceMs;
  }
  Check(waited < 200, "a starved worker's pipeline is in hand within 200 ms (waited " + std::to_string(waited) + ")");
  // And a worker that cannot be raised (Linux, one-way lowering) or a driver that is slow: the render thread
  // makes it itself after kMakeHereAfterMs, never after seconds.
  uint32_t t = 0;
  while (Next(At(t, true)) != Step::kMakeHere && t < 10000) {
    t += kSliceMs;
  }
  Check(t >= kMakeHereAfterMs && t < kMakeHereAfterMs + kSliceMs, "a wait that cannot be raised ends at kMakeHereAfterMs");
}

void TestUnknownBuilder() {
  // The worker says which one it is a moment after the state reads "building": no raise before then, but the
  // second compile does not depend on it.
  Check(Next(At(kRaiseAfterMs + 100, false, false)) == Step::kKeepWaiting, "no raise while the worker is unknown");
  Check(Next(At(kRaiseAfterMs + 100, false, true)) == Step::kRaise, "the raise comes once the worker is known");
  Check(Next(At(kMakeHereAfterMs, false, false)) == Step::kMakeHere, "the render thread makes it too whether or not the worker is known");
}

void TestCannotMakeHere() {
  Check(Next(At(kMakeHereAfterMs + 1000, true, true, false)) == Step::kKeepWaiting,
        "a caller that cannot make the pipeline keeps waiting (the raise still happens)");
  Check(Next(At(kRaiseAfterMs, false, true, false)) == Step::kRaise, "and raises the worker");
}

void TestOrderOfSteps() {
  // Over a whole wait the steps come in order and each at most once.
  uint32_t raises = 0;
  uint32_t makes = 0;
  bool raised = false;
  bool made_before_raise = false;
  for (uint32_t ms = 0; ms <= 2000; ms += kSliceMs) {
    const Step step = Next(At(ms, raised));
    if (step == Step::kRaise) {
      ++raises;
      raised = true;
    }
    if (step == Step::kMakeHere) {
      ++makes;
      made_before_raise = made_before_raise || !raised;
      break;
    }
  }
  Check(raises == 1, "one raise per wait");
  Check(makes == 1, "one make-here per wait");
  Check(!made_before_raise, "the raise comes before the make-here");
}

void TestVisibleDrawPromotesWork() {
  Check(VisibleNext(true, false, false, false, false) == VisibleStep::kQueue,
        "a visible queued pipeline goes ahead of unrequested list work");
  Check(VisibleNext(true, false, true, false, false) == VisibleStep::kNone,
        "a queued pipeline is promoted only once");
  Check(VisibleNext(false, true, true, false, true) == VisibleStep::kRaise,
        "a promoted pipeline already being built still raises its worker");
  Check(VisibleNext(false, true, false, false, false) == VisibleStep::kNone,
        "a worker that has not published its identity is not marked raised");
  Check(VisibleNext(false, true, false, false, true) == VisibleStep::kRaise,
        "a later draw raises the worker after its identity is published");
  Check(VisibleNext(false, true, false, true, true) == VisibleStep::kNone,
        "a worker already raised is not raised again");
  Check(VisibleNext(false, false, false, false, true) == VisibleStep::kNone,
        "a finished pipeline does not raise its former worker");
  Check(NormalWorkerPriority(false, false, true), "visible queued work has normal priority");
  Check(!NormalWorkerPriority(false, false, false), "unrequested list work remains background work");
  Check(NormalWorkerPriority(true, false, false) && NormalWorkerPriority(false, true, false),
        "boot and setup work retain normal priority");
  Check(VisibleRequestFrame(5, 100, true) == 100,
        "a speculative pipeline's visible wait starts on promotion");
  Check(VisibleRequestFrame(5, 100, false) == 5,
        "a draw's own pipeline request retains its original wait start");
}

void TestPendingTimes() {
  Check(FramesWithoutLookup(10, 15, 2) == 4,
        "frames without a lookup are kept separate from the pending span");
  Check(FramesWithoutLookup(10, 10, 1) == 0 && FramesWithoutLookup(10, 9, 1) == 0,
        "same-frame and completed-before-lookup cases cannot underflow");
  const std::vector<uint64_t> starts{100, 110, 120};
  Check(FrameAt(starts, 7, 109) == 7 && FrameAt(starts, 7, 110) == 8 &&
            FrameAt(starts, 7, 125) == 9,
        "worker completion is assigned to the frame containing its timestamp");
  const auto queued = SplitPendingTimes(100, 140, 230);
  Check(queued.queue_us == 40 && queued.build_us == 90 && queued.full_build_us == 90,
        "a queued draw reports queue and build separately");
  const auto building = SplitPendingTimes(150, 100, 230);
  Check(building.queue_us == 0 && building.build_us == 80 && building.full_build_us == 130,
        "a draw arriving during a build reports both the remaining and whole build");
  const auto ready = SplitPendingTimes(250, 100, 230);
  Check(ready.queue_us == 0 && ready.build_us == 0 && ready.full_build_us == 130,
        "a build that ended before the draw has no remaining wait");
  const auto claimed = SplitRenderFallback(100, 0, 0, 140, 230);
  Check(claimed.queue_us == 40 && claimed.worker_us == 0 && claimed.render_us == 90,
        "a render-thread claim records its queue and own build");
  const auto parallel = SplitRenderFallback(100, 120, 0, 180, 230);
  Check(parallel.queue_us == 20 && parallel.worker_us == 60 && parallel.render_us == 50,
        "a render-thread fallback separates the worker wait from its build");
  const auto failed = SplitRenderFallback(100, 120, 150, 180, 230);
  Check(failed.queue_us == 20 && failed.worker_us == 30 && failed.between_us == 30 && failed.render_us == 50,
        "a completed worker failure is not counted as a continuing build");
}

}  // namespace

int main() {
  TestOrdinaryCompileIsLeftAlone();
  TestRaiseThenMakeHere();
  TestTheFiveSecondWait();
  TestUnknownBuilder();
  TestCannotMakeHere();
  TestOrderOfSteps();
  TestVisibleDrawPromotesWork();
  TestPendingTimes();
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  std::printf(g_failed == 0 ? "RESULT PASS\n" : "RESULT FAIL\n");
  return g_failed == 0 ? 0 : 1;
}
