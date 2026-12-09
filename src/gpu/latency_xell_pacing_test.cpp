#include "latency_xell_pacing.h"
#include "present_rules.h"

#include <cstdio>
#include <vector>

namespace {

using mcla::gpu::latency::StandaloneXellMode;
using mcla::gpu::latency::XellMode;
using mcla::gpu::latency::XellPacing;
using Result = XellPacing::Result;

int failures = 0;

void Check(bool condition, const char* what) {
  if (!condition) {
    ++failures;
    std::printf("FAIL: %s\n", what);
  }
}

struct Fixture {
  XellPacing pacing;
  std::vector<XellMode> mode_calls;
  int retired_deadlines = 0;
  int drain_starts = 0;
  int discarded_contexts = 0;
  bool pending_deadline = true;
  bool driver_busy = false;
  bool gpu_busy = false;
  bool accept_mode = true;

  Result Step(XellMode request) {
    return pacing.Update(request, [&] {
      ++drain_starts;
      retired_deadlines += pending_deadline;
      pending_deadline = false;
    }, [&] { return !driver_busy && !gpu_busy; }, [&](XellMode mode) {
      mode_calls.push_back(mode);
      return accept_mode;
    }, [&] { ++discarded_contexts; });
  }
};

void CheckModes() {
  Check(StandaloneXellMode(true, true, false, false, 60) == XellMode{true, 16667},
        "60 FPS uses a minimum interval in microseconds");
  Check(StandaloneXellMode(true, true, false, false, 120) == XellMode{true, 8334},
        "120 FPS rounds the minimum interval up");
  Check(StandaloneXellMode(true, true, false, false, 0) == XellMode{true, 0},
        "uncapped keeps XeLL enabled without its cap");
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
  Check(f.Step(capped) == Result::kSettled && f.pacing.OwnsPacing() &&
            f.mode_calls == std::vector{capped}, "only a successful mode change publishes XeLL");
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
  f.accept_mode = false;
  Check(f.Step(capped) == Result::kRefused && !f.pacing.OwnsPacing() && f.discarded_contexts == 1,
        "a refused activation discards the uncertain context and keeps ordinary pacing");
  Check(f.Step(capped) == Result::kUnchanged && f.mode_calls.size() == 1,
        "a steady refusal does not retry each frame");
  f.accept_mode = true;
  f.Step({});
  Check(f.Step(capped) == Result::kSettled && f.pacing.OwnsPacing(),
        "a new request can activate a replacement context");
  f.accept_mode = false;
  Check(f.Step({}) == Result::kRefused && !f.pacing.OwnsPacing() && f.discarded_contexts == 2,
        "a refused disable cannot leave both XeLL and ordinary pacing active");
}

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
  CheckDisplayChange();
  std::printf("XeLL pacing: %d failure(s)\n", failures);
  return failures != 0;
}
