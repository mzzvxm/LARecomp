#include "latency_frame_ids.h"

#include <array>
#include <cstdio>
#include <latch>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace mcla::gpu::latency;
using Phase = FramePhase;

constexpr std::array through_submit = {Phase::kSleep, Phase::kSimulationStart, Phase::kInputSample,
                                       Phase::kSimulationEnd, Phase::kRenderSubmitStart,
                                       Phase::kRenderSubmitEnd};
constexpr uint32_t kEpoch = 4;
int failures = 0;

void Check(bool condition, const char* message) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", message);
    ++failures;
  }
}

struct RecordingReducer {
  std::vector<std::pair<FrameId, Phase>> calls;

  bool Send(FrameIds& ids, FrameId id, Phase phase, uint32_t epoch = kEpoch, bool success = true) {
    return ids.Advance(id, epoch, phase, [&] {
      calls.emplace_back(id, phase);
      return success;
    });
  }

  void Submit(FrameIds& ids, FrameId id) {
    for (Phase phase : through_submit) Check(Send(ids, id, phase), "phase through render submit");
  }
};

void PairAcrossDelayedPresent() {
  FrameIds ids;
  RecordingReducer reducer;
  Check(!ids.Start(kEpoch), "no frame before attachment");
  Check(ids.Attach() && !ids.Attach(), "one attachment");
  const auto delayed = ids.Start(kEpoch);
  Check(delayed.value == 1 && delayed.epoch == kEpoch, "first token carries sequence and epoch");
  Check(!reducer.Send(ids, delayed, Phase::kSimulationStart), "sleep before simulation");
  reducer.Submit(ids, delayed);
  Check(!reducer.Send(ids, delayed, Phase::kSleep), "no duplicate sleep");
  Check(!reducer.Send(ids, delayed, Phase::kRenderSubmitStart) &&
            !reducer.Send(ids, delayed, Phase::kRenderSubmitEnd), "no duplicate render markers");
  Check(!reducer.Send(ids, delayed, Phase::kPresentEnd), "present end requires present start");

  const auto missed = ids.Start(kEpoch);
  Check(reducer.Send(ids, missed, Phase::kSleep), "sleep for an update with no hand-over");
  for (int i = 0; i < 20; ++i) ids.Start(kEpoch);
  Check(!reducer.Send(ids, missed, Phase::kSimulationStart), "a missed hand-over cannot be revived");
  const auto no_present = ids.Start(kEpoch);
  reducer.Submit(ids, no_present);
  ids.Discard(no_present);
  const auto next = ids.Start(kEpoch);
  reducer.Submit(ids, next);
  Check(!reducer.Send(ids, no_present, Phase::kPresentStart), "discarded submission cannot present");
  Check(!reducer.Send(ids, {}, Phase::kPresentStart), "idle present has no id");

  Check(reducer.Send(ids, delayed, Phase::kPresentStart), "delayed present retains its own start");
  Check(reducer.Send(ids, next, Phase::kPresentStart) && reducer.Send(ids, next, Phase::kPresentEnd),
        "another present keeps its own pair");
  Check(reducer.Send(ids, delayed, Phase::kPresentEnd), "delayed present retains its own end");
  Check(!reducer.Send(ids, delayed, Phase::kPresentEnd), "present only once per id");
  std::vector<Phase> phases;
  for (auto [id, phase] : reducer.calls) {
    if (id == delayed) phases.push_back(phase);
  }
  std::vector expected(through_submit.begin(), through_submit.end());
  expected.push_back(Phase::kPresentStart);
  expected.push_back(Phase::kPresentEnd);
  Check(phases == expected, "the deferred token carries every phase exactly once");
}

void RejectOldOrFailedFrames() {
  FrameIds ids;
  RecordingReducer reducer;
  Check(ids.Attach(), "attach for epoch check");
  const auto old = ids.Start(kEpoch);
  reducer.Submit(ids, old);
  Check(!reducer.Send(ids, old, Phase::kPresentStart, kEpoch + 1), "reducer changes before next update");
  const auto fresh = ids.Start(kEpoch + 1);
  Check(!reducer.Send(ids, old, Phase::kPresentStart), "the old epoch is rejected after next update");
  Check(!reducer.Send(ids, FrameId{fresh.value, kEpoch}, Phase::kSleep), "an old epoch cannot take a live id");
  ids.Discard(FrameId{fresh.value, kEpoch});
  Check(reducer.Send(ids, fresh, Phase::kSleep, kEpoch + 1), "old epoch cannot discard a new frame");
  Check(!reducer.Send(ids, fresh, Phase::kSimulationStart, kEpoch + 1, false), "driver refusal is returned");
  Check(!reducer.Send(ids, fresh, Phase::kInputSample, kEpoch + 1), "driver refusal retires the frame");
  const auto aborted = ids.Start(kEpoch + 1);
  try {
    ids.Advance(aborted, kEpoch + 1, Phase::kSleep, []() -> bool { throw std::runtime_error("abort"); });
    Check(false, "exception reached the caller");
  } catch (const std::runtime_error&) {
    Check(!reducer.Send(ids, aborted, Phase::kSimulationStart, kEpoch + 1), "unwind retires the frame");
  }
  ids.Detach();
  Check(ids.Quiesced() && ids.Attach(), "unwind releases the in-flight claim");
}

void ResetOnlyAfterWrap() {
  FrameIds ids(UINT32_MAX - 2);
  RecordingReducer reducer;
  Check(ids.Attach(), "attach near wrap");
  const auto before = ids.Start(kEpoch);
  Check(XellFrameId(before) == UINT32_MAX - 1 && !ids.NeedsReset(), "penultimate sdk id");
  const auto last = ids.Start(kEpoch);
  Check(XellFrameId(last) == UINT32_MAX && ids.NeedsReset(), "last sdk id requires reset");
  Check(!ids.ReadyToReset(), "wrap cannot start while the last frame is live");
  Check(!ids.Start(kEpoch) && !ids.Attach(), "no new token or reset while attached at wrap");
  reducer.Submit(ids, last);
  Check(reducer.Send(ids, last, Phase::kPresentStart) && reducer.Send(ids, last, Phase::kPresentEnd),
        "last id still completes before reset");
  Check(ids.ReadyToReset(), "wrap can fence the queue after the last present");
  ids.Detach();
  Check(ids.Quiesced() && ids.Attach(), "quiesce before replacing the session");
  const auto first = ids.Start(kEpoch);
  Check(first.value == uint64_t{UINT32_MAX} + 1 && XellFrameId(first) == 1 && !ids.NeedsReset(),
        "sdk id wraps after reset while the wide id advances");
  Check(!reducer.Send(ids, last, Phase::kSleep) && reducer.Send(ids, first, Phase::kSleep),
        "old token remains invalid across reattachment with the same epoch");
  Check(XellFrameId({}) == 0, "zero means unmarked");
  FrameIds exhausted(UINT64_MAX);
  Check(exhausted.Attach() && !exhausted.Start(kEpoch), "wide counter never rolls over");
}

void DetachWhileSleeping() {
  FrameIds ids;
  RecordingReducer reducer;
  Check(ids.Attach(), "attach before the in-flight test");
  const auto first = ids.Start(kEpoch);
  std::latch entered(1), release(1);
  bool completed = false;
  std::thread sleeper([&] {
    bool called = false;
    completed = ids.Advance(first, kEpoch, Phase::kSleep, [&] {
      called = true;
      entered.count_down();
      release.wait();
      return true;
    });
    if (!called) entered.count_down();
  });
  entered.wait();
  Check(!reducer.Send(ids, first, Phase::kSleep) &&
            !reducer.Send(ids, first, Phase::kSimulationStart), "in-flight sleep blocks duplicate and next phase");
  ids.Discard(first);
  const auto replacement = ids.Start(kEpoch);
  reducer.Submit(ids, replacement);
  Check(reducer.Send(ids, replacement, Phase::kPresentStart), "discard leaves a fresh token usable");
  ids.Detach();
  Check(!ids.Quiesced() && !ids.Attach() && !ids.Start(kEpoch), "detach closes the gate and waits for quiescence");
  Check(!reducer.Send(ids, replacement, Phase::kPresentEnd), "detached context gets no new markers");
  release.count_down();
  sleeper.join();
  Check(completed && ids.Quiesced() && ids.Attach(), "in-flight callback drains after detach");
  Check(!reducer.Send(ids, replacement, Phase::kPresentEnd), "a detached present cannot end in a new context");
  Check(reducer.Send(ids, ids.Start(kEpoch), Phase::kSleep), "fresh context accepts a fresh token");
}

}  // namespace

int main() {
  PairAcrossDelayedPresent();
  RejectOldOrFailedFrames();
  ResetOnlyAfterWrap();
  DetachWhileSleeping();
  std::printf("XeLL frame IDs: %d failure(s)\n", failures);
  return failures != 0;
}
