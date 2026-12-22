#include "latency_frame_ids.h"
#include "latency_reflex.h"
#include "latency_xell_pacing.h"

#include <algorithm>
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

void CheckReflexSleepMode() {
  for (bool request_boost : {false, true}) {
    const auto off = D3D12ReflexSleepMode(false, request_boost);
    Check(!off.enabled && !off.boost && !off.optimize_with_markers, "Reflex off stays neutral");
  }
  const auto on = D3D12ReflexSleepMode(true, false);
  Check(on.enabled && !on.boost && on.optimize_with_markers, "Reflex on keeps marker optimization");
  const auto boost = D3D12ReflexSleepMode(true, true);
  Check(boost.enabled && boost.boost && !boost.optimize_with_markers,
        "Reflex Boost requests high clocks without marker optimization");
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

void CheckFrameGenerationMarkerDrain() {
  XellFgHandover handover;
  std::latch entered(1), finish(1);
  std::thread marker([&] { handover.Marker([&] { entered.count_down(); finish.wait(); }); });
  entered.wait();
  handover.Request(true);
  int calls = 0;
  Check(!handover.Marker([&] { ++calls; }) && calls == 0, "new old-reducer markers stop at request");
  Check(!handover.Quiesce([&] { ++calls; return true; }) && calls == 0 && !handover.Ready(),
        "an in-flight old marker prevents disable and acknowledgement");
  finish.count_down();
  marker.join();
  Check(handover.Quiesce([&] { ++calls; return true; }) && handover.Ready() && calls == 1,
        "the disabled reducer is acknowledged after the old marker leaves");
  handover.Request(false);
  Check(!handover.Marker([&] { ++calls; }), "markers stay stopped until XeLL drains");
  handover.ReleaseAfterXellDrain();
  Check(handover.Marker([&] { ++calls; }) && calls == 2, "markers resume after the XeLL drain");
  handover.Request(true);
  handover.Stop();
  Check(handover.Stopped() && !handover.Ready() && !handover.Marker([&] { ++calls; }) &&
        !handover.Quiesce([&] { ++calls; return true; }) && calls == 2,
        "device loss stops markers and disable calls");
  handover.Reset();
  Check(!handover.Stopped() && handover.Marker([&] { ++calls; }) && calls == 3,
        "a new session accepts reducer calls again");
}

void CheckFailedProxySuspension() {
  FrameIds ids;
  XellPacingState state;
  state.SetOwner(true);
  Check(ids.Attach(), "attach the proxy failure fixture");
  const auto id = ids.Start(kEpoch);
  std::latch entered(1), finish(1);
  std::thread marker([&] {
    ids.Advance(id, kEpoch, Phase::kSleep, [&] { entered.count_down(); finish.wait(); return true; });
  });
  entered.wait();
  XellPacing pacing;
  pacing.Restart();
  const auto result = pacing.Update(XellMode{true, 16667}, false, XellPacing::Clock::now(), [&] {
    BeginXellDrain(pacing, state, false, [&] { ids.Detach(); });
  }, [] {}, [](auto) { return XellPacing::Drain::kReady; }, [](auto, bool) { return true; });
  const auto safe = [&] { return XellProxyTeardownReady(pacing.Stopped(), state.BlocksSchedule(), ids.Quiesced()); };
  Check(result == XellPacing::Result::kUnchanged && pacing.Stopped(),
        "failed proxy suspension stops the controller through the drain callback");
  Check(!safe(), "a failed suspension cannot destroy the proxy during an in-flight XeLL call");
  Check(!XellProxyTeardownReady(false, true, false), "an ordinary drain also prevents proxy teardown");
  finish.count_down();
  marker.join();
  Check(safe(), "the proxy can retire after the in-flight call finishes");
}

void RecoverAnIsolatedMarkerFailure() {
  FrameIds ids;
  XellPacingState state;
  state.SetOwner(true);
  Check(ids.Attach(), "attach the marker-failure fixture");
  bool paced = false;
  std::vector<std::pair<uint64_t, Phase>> calls;
  auto send = [&](FrameId id, Phase phase, bool accepted = true) {
    return ids.Advance(id, kEpoch, phase, [&] {
      return state.Emit(id, phase, true, paced, [&] {
        calls.emplace_back(id.value, phase);
        return accepted;
      });
    });
  };
  auto submit = [&](FrameId id) {
    for (auto phase : through_submit) Check(send(id, phase), "ordered call before present");
  };
  auto first = ids.Start(kEpoch), second = FrameId{};
  submit(first);
  second = ids.Start(kEpoch);
  submit(second);
  Check(send(second, Phase::kPresentStart, false) == false && !state.Failed(),
        "one rejected present marker keeps pacing available");
  Check(state.MarkerFailures() == 1, "the rejected marker is counted");
  Check(send(first, Phase::kPresentStart) && send(first, Phase::kPresentEnd),
        "an older present can finish after a rejected marker");
  const auto third = ids.Start(kEpoch);
  Check(send(third, Phase::kSleep) && !send(third, Phase::kSimulationStart, false) && state.Failed(),
        "a second failed frame still stops pacing despite an older successful present");
  Check(state.MarkerFailures() == 2, "both rejected markers are counted");
  Check(state.TakeMarkerFailures() == 2 && state.MarkerFailures() == 0,
        "the summary consumes the marker failure count once");
  Check(calls.front() == std::pair(first.value, Phase::kSleep), "sleep is the first call for the frame");
  state.ResetFailure();
  Check(!state.Failed(), "a new context clears the failure streak");
  const auto healthy = ids.Start(kEpoch);
  submit(healthy);
  Check(send(healthy, Phase::kPresentStart) && send(healthy, Phase::kPresentEnd),
        "a complete frame follows the rebuilt context");
  const auto after = ids.Start(kEpoch);
  Check(!send(after, Phase::kSleep, false) && state.Failed() && !paced,
        "a failed sleep immediately returns pacing for that frame");
  ids.Detach();
}

void RecoverEveryMarkerPhase() {
  constexpr std::array phases = {Phase::kSimulationStart, Phase::kInputSample, Phase::kSimulationEnd,
      Phase::kRenderSubmitStart, Phase::kRenderSubmitEnd, Phase::kPresentStart, Phase::kPresentEnd};
  for (const auto refused : phases) {
    FrameIds ids;
    XellPacingState state;
    bool paced = false;
    state.SetOwner(true);
    Check(ids.Attach(), "attach for a rejected marker");
    auto run = [&](Phase fail) {
      const auto id = ids.Start(kEpoch);
      for (auto phase : {Phase::kSleep, Phase::kSimulationStart, Phase::kInputSample,
                         Phase::kSimulationEnd, Phase::kRenderSubmitStart, Phase::kRenderSubmitEnd,
                         Phase::kPresentStart, Phase::kPresentEnd}) {
        const bool ok = ids.Advance(id, kEpoch, phase, [&] {
          return state.Emit(id, phase, true, paced, [&] { return phase != fail; });
        });
        if (!ok) return;
      }
    };
    run(refused);
    Check(!state.Failed() && state.MarkerFailures() == 1, "one marker failure is tolerated and counted");
    run(Phase::kSleep);  // An unsuccessful sleep is never tolerated.
    Check(state.Failed() && !paced, "sleep failure always restores ordinary pacing");
    state.ResetFailure();
    run(refused);
    run(static_cast<Phase>(255));  // A complete later frame clears the marker-failure streak.
    run(refused);
    Check(!state.Failed(), "one completed frame clears an earlier marker failure");
  }
  XellPacingState state;
  bool paced = false;
  state.Emit({1, kEpoch, 0}, Phase::kSimulationStart, true, paced, [] { return false; });
  state.SetOwner(true);
  state.Emit({2, kEpoch, 0}, Phase::kSimulationStart, true, paced, [] { return false; });
  Check(!state.Failed() && state.MarkerFailures() == 2,
        "taking ownership resets the pass-through streak but retains its count");
  XellPacingState reordered;
  reordered.SetOwner(true);
  reordered.Emit({9, kEpoch, 0}, Phase::kPresentStart, true, paced, [] { return false; });
  reordered.Emit({8, kEpoch, 0}, Phase::kPresentStart, true, paced, [] { return false; });
  Check(reordered.Failed(), "two failed in-flight frames stop pacing even when their results reorder");
}

void LimitEveryMarker() {
  constexpr uint32_t limit = kXellLastFrameId;
  FrameIds ids(uint64_t{limit} - 3);
  std::vector<uint32_t> sent;
  const auto send = [&](FrameId id, Phase phase) {
    return ids.Advance(id, kEpoch, phase, [&] {
      const auto native = XellFrameId(id);
      sent.push_back(native);
      return native != 0 && native <= limit;
    });
  };
  const auto frame = [&] {
    const auto id = ids.Start(kEpoch);
    if (!id) return id;
    for (auto phase : through_submit) Check(send(id, phase), "each XeLL phase uses an in-range ID");
    Check(send(id, Phase::kPresentStart) && send(id, Phase::kPresentEnd),
          "both present phases use the same in-range ID");
    return id;
  };
  Check(ids.Attach(), "attach the limited frame stream");
  Check(!send({}, Phase::kSleep) && sent.empty(), "zero never reaches the reducer");
  frame();
  frame();
  const auto last = frame();
  Check(XellFrameId(last) == limit && ids.NeedsReset() && ids.ReadyToReset(),
        "the last allowed ID requests a reset after present");
  const auto forbidden = frame();
  Check(!forbidden, "no frame is admitted beyond the limit");
  ids.Detach();
  struct Chain { bool using_xess_proxy() const { return true; } } chain;
  auto game = std::make_shared<RecordingReducer>();
  auto proxy = game;
  Check(ids.Quiesced() && ReplaceXellForChain(chain, [&] {
    proxy.reset();
    const bool replaced = ReplaceUnsharedXell(game, [] { return std::make_shared<RecordingReducer>(); });
    proxy = game;
    return replaced;
  }, [] { return false; }, [] { return true; }) && proxy == game && ids.Attach(),
        "the drained proxy and game attach the same new context");
  const auto first = frame();
  Check(XellFrameId(first) == 1, "the first ID of the new context is one");
  Check(!sent.empty() && *std::max_element(sent.begin(), sent.end()) == limit,
        "the SDK sees the complete allowed range and nothing beyond it");
}

void PairAcrossDelayedPresent() {
  FrameIds ids;
  RecordingReducer reducer;
  Check(!ids.Start(kEpoch), "no frame before attachment");
  Check(ids.Attach() && !ids.Attach(), "one attachment");
  Check(!ids.Quiesced(), "an attached tracker is open even without calls in flight");
  const auto delayed = ids.Start(kEpoch, 900);
  Check(delayed.value == 1 && delayed.epoch == kEpoch && delayed.game_frame == 900,
        "first token carries its sequence, epoch and game frame");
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
  const auto next = ids.Start(kEpoch, 924);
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
  Check(ids.HeldCount() == 0 && !reducer.Send(ids, fresh, Phase::kSimulationStart, kEpoch + 1),
        "driver refusal erases the frame and prevents retry of the same phase");
  const auto aborted = ids.Start(kEpoch + 1);
  try {
    ids.Advance(aborted, kEpoch + 1, Phase::kSleep, []() -> bool { throw std::runtime_error("abort"); });
    Check(false, "exception reached the caller");
  } catch (const std::runtime_error&) {
    Check(ids.HeldCount() == 0 && !reducer.Send(ids, aborted, Phase::kSleep, kEpoch + 1),
          "unwind erases the frame and prevents retry of the same phase");
  }
  ids.Detach();
  Check(ids.Quiesced() && ids.Attach(), "unwind releases the in-flight claim");
}

void RetireCompletedAndDiscardedFrames() {
  FrameIds ids;
  RecordingReducer reducer;
  Check(ids.Attach(), "attach before a sequence of frames");
  bool exactly_one_held = true;
  bool presented_frames_retired = true;
  bool discarded_frames_retired = true;
  for (int i = 0; i < 128; ++i) {
    const auto id = ids.Start(kEpoch);
    reducer.Submit(ids, id);
    const auto held = ids.HeldCount();
    exactly_one_held &= held == 1;
    if (i % 2 == 0) {
      Check(reducer.Send(ids, id, Phase::kPresentStart) && reducer.Send(ids, id, Phase::kPresentEnd),
            "complete a presented frame");
      presented_frames_retired &= ids.HeldCount() + 1 == held;
    } else {
      ids.Discard(id);
      discarded_frames_retired &= ids.HeldCount() + 1 == held;
    }
  }
  Check(exactly_one_held, "held tokens stay bounded across successive frames");
  Check(presented_frames_retired, "completed presents erase their tokens");
  Check(discarded_frames_retired, "discarded submissions erase their tokens");
}

void SupersedeUpdateWhileSleeping() {
  FrameIds ids;
  RecordingReducer reducer;
  Check(ids.Attach(), "attach before superseding an in-flight update");
  const auto old = ids.Start(kEpoch);
  std::latch entered(1), release(1);
  bool completed = false;
  std::thread sleeper([&] {
    bool called = false;
    completed = ids.Advance(old, kEpoch, Phase::kSleep, [&] {
      called = true;
      entered.count_down();
      release.wait();
      return true;
    });
    if (!called) entered.count_down();
  });
  entered.wait();
  const auto replacement = ids.Start(kEpoch);
  Check(replacement.value == old.value + 1 && ids.HeldCount() == 1,
        "a new update retires an unhanded token even during its callback");
  release.count_down();
  sleeper.join();
  Check(completed && !reducer.Send(ids, old, Phase::kSimulationStart),
        "the old callback can finish but cannot revive its token");
  Check(ids.HeldCount() == 1 && reducer.Send(ids, replacement, Phase::kSleep),
        "the replacement keeps its own first phase");
}

void ResetOnlyAfterWrap() {
  FrameIds ids(kXellLastFrameId - 2);
  auto reducer = std::make_shared<RecordingReducer>();
  auto proxy = reducer;
  Check(ids.Attach(), "attach near wrap");
  Check(!ids.ReadyToReset(), "an empty attached tracker needs a pending wrap to reset");
  const auto before = ids.Start(kEpoch);
  Check(XellFrameId(before) == kXellLastFrameId - 1 && !ids.NeedsReset(), "penultimate sdk id");
  const auto last = ids.Start(kEpoch);
  Check(XellFrameId(last) == kXellLastFrameId && ids.NeedsReset(), "last sdk id requires reset");
  Check(!ids.ReadyToReset(), "wrap cannot start while the last frame is live");
  Check(!ids.Start(kEpoch) && !ids.Attach(), "no new token or reset while attached at wrap");
  reducer->Submit(ids, last);
  Check(reducer->Send(ids, last, Phase::kPresentStart) && reducer->Send(ids, last, Phase::kPresentEnd),
        "last id still completes before reset");
  Check(ids.ReadyToReset(), "wrap can fence the queue after the last present");
  ids.Detach();
  Check(ids.NeedsReset() && !ids.ReadyToReset(), "a drained tracker at wrap must stay attached to reset");
  Check(ids.Attach(false) && ids.ReadyToReset() && !ids.Start(kEpoch),
        "resuming markers for the same context cannot reuse an SDK ID");
  ids.Detach();
  Check(ids.Quiesced(), "quiesce before replacing the session");
  std::weak_ptr<RecordingReducer> retired = reducer;
  const auto create = [&] {
    Check(retired.expired(), "destroy the old context before creating its successor");
    return std::make_shared<RecordingReducer>();
  };
  Check(!ReplaceUnsharedXell(reducer, create) && reducer == proxy,
        "a live proxy and the game still share the old context");
  proxy.reset();
  Check(ReplaceUnsharedXell(reducer, create), "replace the drained context after proxy teardown");
  proxy = reducer;
  Check(ids.Attach(), "attach the rebuilt proxy and marker stream to the replacement");
  const auto first = ids.Start(kEpoch);
  Check(first.value == uint64_t{kXellLastFrameId} + 1 && XellFrameId(first) == 1 && !ids.NeedsReset(),
        "sdk id wraps after reset while the wide id advances");
  Check(proxy == reducer && !proxy->Send(ids, last, Phase::kSleep) && reducer->Send(ids, first, Phase::kSleep),
        "old token remains invalid across reattachment with the same epoch");
  Check(XellFrameId({}) == 0, "zero means unmarked");
  FrameIds exhausted(UINT64_MAX);
  Check(exhausted.Attach() && !exhausted.Start(kEpoch), "wide counter never rolls over");
}

void ResetWithProxy() {
  FrameIds ids(kXellLastFrameId - 1);
  auto game = std::make_shared<RecordingReducer>();
  auto proxy = game;
  XellPacing pacing;
  pacing.Restart();
  Check(ids.Attach(), "attach the proxy's frame stream");
  const auto last = ids.Start(kEpoch);
  game->Submit(ids, last);
  Check(game->Send(ids, last, Phase::kPresentStart) && game->Send(ids, last, Phase::kPresentEnd),
        "the final proxy frame completes before reset");
  Check(ids.ReadyToReset(), "the final proxy frame requests a reset");

  struct Chain {
    bool using_xess_proxy() const { return true; }
  } chain;
  std::weak_ptr<RecordingReducer> old = game;
  std::vector<int> events;
  const auto result = pacing.Update({}, ids.ReadyToReset(), XellPacing::Clock::now(), [&] {
    events.push_back(1);
    ids.Detach();
  }, [&] { events.push_back(2); }, [&](auto) {
    events.push_back(3);
    return ids.Quiesced() ? XellPacing::Drain::kReady : XellPacing::Drain::kPending;
  }, [&](XellMode, bool replace) {
    return replace && ReplaceXellForChain(chain, [&] {
      events.push_back(5);
      proxy.reset();
      const bool installed = ReplaceUnsharedXell(game, [&] {
        Check(old.expired(), "destroy the old proxy context before creating the next");
        return std::make_shared<RecordingReducer>();
      });
      proxy = game;
      return installed;
    }, [&] {
      events.push_back(6);
      return false;
    }, [&] { events.push_back(4); return true; });
  });
  Check(result == XellPacing::Result::kSettled && events == std::vector<int>({1, 2, 3, 4, 5}),
        "drain and idle before rebuilding the proxy around a new context");
  Check(proxy == game && ids.Attach(), "game and rebuilt proxy retain one context");
  const auto next = ids.Start(kEpoch);
  Check(XellFrameId(next) == 1 && game->Send(ids, next, Phase::kSleep),
        "markers continue with the first ID of the new context");
  const auto rearmed = pacing.Update({true, 16667}, false, XellPacing::Clock::now(),
                                     [] {}, [] {}, [](auto) { return XellPacing::Drain::kReady; },
                                     [](XellMode mode, bool replace) { return mode.enabled && !replace; });
  Check(rearmed == XellPacing::Result::kSettled && pacing.OwnsPacing(),
        "standalone pacing can resume after the rebuilt proxy leaves");

  bool replacement_called = false;
  Check(!ReplaceXellForChain(chain, [&] { replacement_called = true; return true; },
                             [] { return true; }, [] { return false; }) && !replacement_called,
        "a failed idle wait leaves the proxy intact");

  proxy.reset();
  Check(!ReplaceUnsharedXell(game, [] { return std::shared_ptr<RecordingReducer>{}; }) && !game,
        "a refused context creation leaves no stale context");
  bool pending = true;
  Check(!RecoverXellAfterProxy(pending, true, [&] { game = std::make_shared<RecordingReducer>(); return true; }) &&
            pending && !game, "recovery waits for the proxy to leave");
  Check(RecoverXellAfterProxy(pending, false, [&] { game = std::make_shared<RecordingReducer>(); return true; }) &&
            game && !pending, "standalone can create a fresh context after the proxy leaves");
  Check(!RecoverXellAfterProxy(pending, false, [] { return true; }), "recovery creates only once");

  FrameIds debug_ids;
  Check(debug_ids.Attach(), "attach the original context");
  const auto ordinary = debug_ids.Start(kEpoch);
  Check(XellFrameId(ordinary) == 1 && !debug_ids.TestNearWrap(),
        "a live context cannot jump to the limit");
  debug_ids.Detach();
  Check(debug_ids.TestNearWrap(), "request a near-limit start on a detached context");
  Check(debug_ids.Attach(), "attach the fresh context");
  Check(!debug_ids.TestNearWrap(), "a live context cannot jump to the limit");
  Check(debug_ids.Start(kEpoch).value == uint64_t{kXellLastFrameId} - 119,
        "the debug request starts close to the wrap");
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
  CheckReflexSleepMode();
  CheckFrameGenerationMarkerDrain();
  CheckFailedProxySuspension();
  RecoverAnIsolatedMarkerFailure();
  RecoverEveryMarkerPhase();
  LimitEveryMarker();
  PairAcrossDelayedPresent();
  RejectOldOrFailedFrames();
  RetireCompletedAndDiscardedFrames();
  SupersedeUpdateWhileSleeping();
  ResetOnlyAfterWrap();
  ResetWithProxy();
  DetachWhileSleeping();
  std::printf("XeLL frame IDs: %d failure(s)\n", failures);
  return failures != 0;
}
