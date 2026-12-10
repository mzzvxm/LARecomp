#include "fg_xess_multiplier.h"

#include <cstdio>
#include <vector>

using mcla::gpu::XessFgMultiplier;
using Result = XessFgMultiplier::Result;

int main() {
  int failures = 0;
  const auto check = [&](bool ok, const char* message) {
    if (!ok) { std::printf("FAIL: %s\n", message); ++failures; }
  };
  XessFgMultiplier state;
  std::vector<uint32_t> calls;
  bool ok = true;
  auto set = [&](uint32_t frames) { calls.push_back(frames); return ok; };
  check(state.Apply(2, false, set) == Result::kUnavailable && calls.empty(), "no SDK call without a cap");
  state.SetLimits(3, 1);
  check(state.maximum() == 2 && state.Apply(4, false, set) == Result::kApplied && calls.back() == 1 &&
        state.requested() == 4 && state.effective() == 2 && state.limited(), "driver override retains the saved choice");
  check(state.Apply(3, false, set) == Result::kUnchanged && calls.size() == 1 && state.limited(),
        "equal effective choice does not call the SDK again");
  state.SetLimits(3, 3);
  check(state.Apply(2, false, set) == Result::kApplied && calls.back() == 1, "initial count is explicit");
  check(state.Apply(3, false, set) == Result::kApplied && calls.back() == 2, "switch to 3x");
  check(state.Apply(4, false, set) == Result::kApplied && calls.back() == 3, "switch to 4x");
  check(state.Apply(2, false, set) == Result::kApplied && calls.back() == 1, "switch back to 2x");
  ok = false;
  check(state.Apply(4, false, set) == Result::kFailed && state.applied() == 2 && state.effective() == 0,
        "failed switch retains the applied count and disables the effective count");
  const auto failed_calls = calls.size();
  ok = true;
  check(state.Apply(2, false, set) == Result::kFailed && calls.size() == failed_calls,
        "a failed proxy makes no further count calls");
  state.SetLimits(99, 99);
  check(state.maximum() == 4 && state.Apply(-1, false, set) == Result::kApplied && state.effective() == 2,
        "a fresh proxy caps the range and accepts the lower edge");
  const auto before_loss = calls.size();
  check(state.Apply(4, true, set) == Result::kFailed && calls.size() == before_loss && state.effective() == 0,
        "device loss prevents SDK calls and clears the effective count");
  state.SetLimits(0, 3);
  check(state.Apply(2, false, set) == Result::kUnavailable && calls.size() == before_loss,
        "a device with no interpolations is unavailable");
  std::printf("XeSS FG multiplier: %d failure(s)\n", failures);
  return failures != 0;
}
