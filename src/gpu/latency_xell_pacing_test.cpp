#include "latency_xell_pacing.h"
#include "present_rules.h"

#ifdef LARECOMP_XESS_ENABLED
#include "latency_xell_context.h"
#endif

#include <cstdio>
#include <vector>

namespace {

using mcla::gpu::latency::StandaloneXellMode;
using mcla::gpu::latency::XellMode;
using mcla::gpu::latency::XellPacing;
using Result = XellPacing::Result;
using Drain = XellPacing::Drain;

int failures = 0;

void Check(bool condition, const char* what) {
  if (!condition) {
    ++failures;
    std::printf("FAIL: %s\n", what);
  }
}

struct Fixture {
  XellPacing pacing;
  XellPacing::Clock::time_point now{};
  std::vector<XellMode> mode_calls;
  int retired_deadlines = 0;
  int drain_starts = 0;
  int replacements = 0;
  bool pending_deadline = true;
  bool driver_busy = false;
  bool gpu_busy = false;
  bool accept_mode = true;
  bool removed = false;
  bool stop_during_drain = false;

  Fixture() { pacing.Restart(); }

  Result Step(XellMode request, bool wrap = false) {
    return pacing.Update(request, wrap, now, [&] { ++drain_starts; }, [&] {
      retired_deadlines += pending_deadline;
      pending_deadline = false;
    }, [&](auto) {
      if (stop_during_drain) pacing.Stop();
      if (removed) return Drain::kFailed;
      return driver_busy || gpu_busy ? Drain::kPending : Drain::kReady;
    }, [&](XellMode mode, bool replace) {
      replacements += replace;
      mode_calls.push_back(mode);
      return accept_mode;
    });
  }
};

void CheckModes() {
  Check(StandaloneXellMode(true, true, false, false, 60) == XellMode{true, 16667},
        "60 FPS uses a minimum interval in microseconds");
  Check(StandaloneXellMode(true, true, false, false, 120) == XellMode{true, 8334},
        "120 FPS rounds the minimum interval up");
  Check(StandaloneXellMode(true, true, false, false, 0) == XellMode{true, 0},
        "uncapped keeps XeLL enabled without its cap");
  Check(StandaloneXellMode(true, true, false, false, -1) == XellMode{true, 0} &&
        StandaloneXellMode(true, true, false, false, 1'000'001) == XellMode{true, 1},
        "negative overrides are uncapped and very high caps still use a positive interval");
  Check(StandaloneXellMode(true, true, true, false, 60) == XellMode{},
        "fixed-step capture owns its own timing");
  Check(StandaloneXellMode(true, true, false, true, 60) == XellMode{},
        "the current frame-generation provider owns its timing");
  Check(StandaloneXellMode(false, true, false, false, 60) == XellMode{},
        "an ineligible output cannot use standalone XeLL");
  Check(StandaloneXellMode(true, false, false, false, 60) == XellMode{},
        "the player can keep ordinary pacing");
}

void CheckHandover() {
  Fixture f;
  constexpr XellMode capped{true, 16667};
  f.driver_busy = f.gpu_busy = true;
  Check(f.Step(capped) == Result::kDraining && !f.pacing.OwnsPacing(),
        "the ordinary owner remains while a driver call is in flight");
  f.driver_busy = false;
  Check(f.Step(capped) == Result::kDraining && f.mode_calls.empty() &&
            f.retired_deadlines == 1 && f.drain_starts == 1,
        "GPU completion is also required and the old deadline retires once");
  f.gpu_busy = false;
  f.pending_deadline = true;  // A swap already in flight when the planner stopped.
  Check(f.Step(capped) == Result::kSettled && f.pacing.OwnsPacing() &&
            f.mode_calls == std::vector{capped} && !f.pending_deadline && f.retired_deadlines == 2,
        "a deadline staged during the drain cannot survive takeover");
  Check(f.Step(capped) == Result::kUnchanged && f.mode_calls.size() == 1,
        "steady-state frames do not call the driver again");

  constexpr XellMode uncapped{true, 0};
  f.gpu_busy = true;
  Check(f.Step(uncapped) == Result::kDraining && f.pacing.OwnsPacing(),
        "changing the cap does not install a second pacing owner");
  Check(f.Step(capped) == Result::kDraining && f.drain_starts == 2,
        "a canceled transition finishes its existing drain");
  f.gpu_busy = false;
  Check(f.Step(capped) == Result::kSettled && f.mode_calls.size() == 1,
        "cancellation reopens admission without changing SDK mode");
  Check(f.Step(uncapped) == Result::kSettled && f.mode_calls.back() == uncapped,
        "a live cap removal reaches the SDK with a zero interval");
  Check(f.Step({}) == Result::kSettled && !f.pacing.OwnsPacing() && f.mode_calls.back() == XellMode{},
        "disabling XeLL restores ordinary pacing");
}

void CheckRefusal() {
  Fixture f;
  constexpr XellMode capped{true, 16667};
  constexpr XellMode slower{true, 33334};
  f.Step(capped);
  f.accept_mode = false;
  Check(f.Step(slower) == Result::kRefused && !f.pacing.OwnsPacing(),
        "a refused cap change returns pacing to the game");
  Check(f.Step(slower, true) == Result::kUnchanged && f.mode_calls.size() == 2,
        "a steady refusal does not retry each frame");
  f.accept_mode = true;
  f.Step({});
  Check(f.Step(capped) == Result::kSettled && f.pacing.OwnsPacing() && f.replacements == 1,
        "a new request uses a fresh context after refusal");
  f.accept_mode = false;
  Check(f.Step({}) == Result::kRefused && !f.pacing.OwnsPacing(),
        "a refused disable cannot leave both XeLL and ordinary pacing active");
}

void CheckReplacementAndStop() {
  Fixture f;
  constexpr XellMode capped{true, 16667};
  f.Step(capped);
  f.gpu_busy = true;
  Check(f.Step(capped, true) == Result::kDraining && f.pacing.Draining() && f.replacements == 0,
        "frame ID wrap cannot create or enable the replacement before the drain");
  f.gpu_busy = false;
  Check(f.Step(capped) == Result::kSettled && f.replacements == 1 && f.mode_calls.size() == 2,
        "the drained wrap enables the new context even when the requested cap is unchanged");
  const auto provider_mode = StandaloneXellMode(true, true, false, true, 60);
  Check(f.Step(provider_mode) == Result::kSettled && !f.pacing.OwnsPacing(),
        "a provider switch returns pacing before the other provider starts");
  f.Step(capped);
  f.stop_during_drain = true;
  Check(f.Step({}) == Result::kUnchanged && !f.pacing.OwnsPacing() && !f.pacing.Draining() &&
        f.mode_calls.size() == 4, "shutdown during a drain clears ownership without another SDK call");
  Check(f.Step(capped) == Result::kUnchanged, "a stopped session cannot revive itself");
  f.pacing.Restart();
  f.stop_during_drain = false;
  Check(f.Step(capped) == Result::kSettled, "a new device starts with a clean pacing controller");
}

void CheckDrainFailure() {
  using mcla::gpu::latency::ReadXellFence;
  using enum mcla::gpu::latency::XellFenceState;
  constexpr XellMode capped{true, 16667};
  Check(ReadXellFence(0) == kPending && ReadXellFence(1) == kReady &&
        ReadXellFence(2) == kReady && ReadXellFence(UINT64_MAX) == kRemoved,
        "D3D12 reports removal with the maximum fence value");
  for (bool removed : {false, true}) {
    Fixture f;
    f.Step(capped);
    f.driver_busy = true;
    f.Step({});
    f.now += XellPacing::kDrainLimit;
    f.removed = removed;
    if (removed) f.now -= std::chrono::milliseconds(1);
    Check(f.Step({}) == Result::kDrainFailed && !f.pacing.OwnsPacing() &&
          !f.pacing.Draining() && f.mode_calls.size() == 1,
          removed ? "device removal releases ownership immediately" :
                    "a stalled driver call releases ownership at the deadline");
  }
}

#ifdef LARECOMP_XESS_ENABLED
void CheckSdkContext() {
  using namespace mcla::gpu::latency;
  struct Api {
    mutable std::vector<xell_sleep_params_t> requests;
    mutable int contexts[2]{};
    bool refuse = false;
    xell_result_t xellD3D12CreateContext(ID3D12Device*, xell_context_handle_t* handle) const {
      *handle = reinterpret_cast<xell_context_handle_t>(&contexts[!requests.empty()]);
      return XELL_RESULT_SUCCESS;
    }
    xell_result_t xellSetSleepMode(xell_context_handle_t, const xell_sleep_params_t* params) const {
      requests.push_back(*params);
      return refuse ? XELL_RESULT_ERROR_UNSUPPORTED_DRIVER : XELL_RESULT_SUCCESS;
    }
  } api;
  auto initial = StartXellContext(api, nullptr);
  SetXellSleepMode(api, initial.context, {true, 16667});
  api.refuse = true;
  Check(SetXellSleepMode(api, initial.context, {true, 33334}) != XELL_RESULT_SUCCESS,
        "the adapter propagates a refused SDK mode");
  api.refuse = false;
  auto replacement = StartXellContext(api, nullptr);
  Check(replacement.context && replacement.context != initial.context && api.requests.size() == 4 &&
        api.requests[1].bLowLatencyMode &&
        api.requests[1].minimumIntervalUs == 16667 && !api.requests.back().bLowLatencyMode &&
        api.requests.back().minimumIntervalUs == 0, "a replacement starts off after an SDK refusal");
}
#endif

void CheckDisplayChange() {
  using namespace mcla::gpu;
  Fixture f;
  f.Step({true, 16667, 1});
  f.gpu_busy = true;
  Check(f.Step({true, 16667, 2}) == Result::kDraining && f.mode_calls.size() == 1,
        "a display change drains even when the cap is unchanged");
  f.gpu_busy = false;
  Check(f.Step({true, 16667, 2}) == Result::kSettled && f.mode_calls.size() == 2,
        "apply the mode for the new display");
  PresentPolicy policy{.d3d12 = true, .vsync = true, .present_wait = true,
                       .dxgi_nowait_test = true, .xell_paced = true};
  Check(ChoosePresentPath(PresentTopology::kSameAdapter, policy) == PresentPath::kD3D12Xell &&
            XellPresentInterval(true) == 1 && XellPresentInterval(false) == 0,
        "XeLL uses blocking flip-model presents and honors VSync with saved present wait");
  policy.frame_generation = true;
  Check(ChoosePresentPath(PresentTopology::kSameAdapter, policy) == PresentPath::kDefault,
        "an active frame generator keeps its present path");
}

}  // namespace

int main() {
  CheckModes();
  CheckHandover();
  CheckRefusal();
  CheckReplacementAndStop();
  CheckDrainFailure();
#ifdef LARECOMP_XESS_ENABLED
  CheckSdkContext();
#endif
  CheckDisplayChange();
  std::printf("XeLL pacing: %d failure(s)\n", failures);
  return failures != 0;
}
