#include "fg_xess_submission.h"
#include "fg_xess_present_status.h"
#include "latency_xell_pacing.h"

#include <cstdio>
#include <vector>

using namespace mcla::gpu;
using latency::FrameId;

struct Fake {
  std::vector<int> calls;
  std::vector<uint32_t> ids;
  int fail = -1;
  bool Call(int call) { calls.push_back(call); return call != fail; }
  bool Constants(uint32_t id) { ids.push_back(id); return id && Call(1); }
  bool Resource(uint32_t id, XessFgResource type) {
    ids.push_back(id);
    return id && Call(2 + static_cast<int>(type));
  }
  bool Enable(bool on) { return Call(on ? 10 : 11); }
  bool PresentId(uint32_t id) { ids.push_back(id); return id && Call(12); }
};

int main() {
  int failures = 0;
  auto check = [&](bool ok, const char* name) {
    if (!ok) { std::fprintf(stderr, "FAIL %s\n", name); ++failures; }
  };
  const FrameId first{1, 3, 40}, next{2, 3, 41}, stale{2, 4, 41};
  {
    XessFgMultiplier multiplier;
    XessFgPresentStats stats;
    XessFgSubmission frames;
    Fake sdk;
    multiplier.SetLimits(3, 3);
    multiplier.Apply(2, false, [](uint32_t) { return true; });
    const auto prepare = [&](FrameId id) {
      return frames.Prepare(id, true, sdk, multiplier.reset_token()) && frames.BeforePresent(id, true, sdk);
    };
    check(prepare(first), "reset frame is tagged and sent to present");
    check(!stats.Observe(multiplier, frames.TakePresentReset(), true, 1, 3) &&
          !multiplier.reset_required() && stats.real == 1 && stats.skipped == 1 && stats.last_skip == 3,
          "warning present consumes the reset and records the skip");
    check(prepare(next) && !stats.Observe(multiplier, frames.TakePresentReset(), true, 2, 0) &&
          stats.generated == 1 && stats.real == 2, "success after warning records a generated frame");
    multiplier.Apply(3, false, [](uint32_t) { return true; });
    check(prepare(first) && stats.Observe(multiplier, frames.TakePresentReset(), true, 1, -1) &&
          multiplier.reset_required(), "hard error retains the reset");
    check(prepare(next) && multiplier.reset_required(), "no present leaves the reset pending");
    const auto previous = frames.TakePresentReset();
    multiplier.Apply(4, false, [](uint32_t) { return true; });
    check(!stats.Observe(multiplier, previous, true, 1, 0) && multiplier.reset_required(),
          "a present tagged before the count change cannot consume the new reset");
    check(prepare(first) && !stats.Observe(multiplier, frames.TakePresentReset(), false, 0, 0) &&
          multiplier.reset_required() && stats.status_failures == 1, "failed status query retains the reset");
    check(prepare(next) && !stats.Observe(multiplier, frames.TakePresentReset(), true, 0, 3) &&
          multiplier.reset_required(), "a status without a presented frame retains the reset");
  }
  XessFgSubmission submission;
  Fake api;
  check(!submission.Prepare({}, true, api), "zero ID is not tagged");
  check(api.calls.empty(), "zero ID made no SDK call");
  check(submission.Prepare(first, true, api), "complete frame is tagged");
  check(api.calls == std::vector<int>({1, 2, 3, 4, 5, 6}), "constants and all five resources tagged in order");
  check(submission.BeforePresent(first, true, api), "matching present enables generation");
  check(api.calls == std::vector<int>({1, 2, 3, 4, 5, 6, 10, 12}), "enable precedes present ID");
  check(api.ids == std::vector<uint32_t>({1, 1, 1, 1, 1, 1, 1}), "every call receives the XeLL ID");
  api.calls.clear();
  check(!submission.BeforePresent(first, true, api), "ID cannot be presented twice");
  check(api.calls == std::vector<int>({11}), "duplicate disables generation");

  api.calls.clear();
  check(submission.Prepare(next, true, api), "next frame is tagged");
  check(!submission.BeforePresent(stale, true, api), "old epoch cannot present a new frame");
  check(api.calls.size() == 6, "old epoch is never sent to SDK");
  api.calls.clear();
  check(submission.Prepare(first, true, api), "another frame is tagged");
  check(!submission.BeforePresent(first, false, api), "XeLL must be ready before enable");
  check(api.calls.size() == 6, "not-ready XeLL never enables generation");
  api.calls.clear();
  check(!submission.Prepare(next, false, api), "missing inputs are not tagged");
  check(api.calls.empty(), "missing inputs make no SDK call");

  XessFgSubmission wrapped;
  Fake wrap_api;
  const FrameId wrap{uint64_t(latency::kXellLastFrameId) + 1, 5, 42};
  check(wrapped.Prepare(wrap, true, wrap_api) && wrapped.BeforePresent(wrap, true, wrap_api),
        "ID after context replacement can be submitted");
  check(wrap_api.ids == std::vector<uint32_t>({1, 1, 1, 1, 1, 1, 1}),
        "tag and present use the same wrapped XeLL ID");

  XessFgSubmission failing;
  Fake bad;
  bad.fail = 4;
  check(!failing.Prepare(first, true, bad), "resource failure refuses frame");
  check(bad.calls == std::vector<int>({1, 2, 3, 4}), "tagging stops on failure");
  bad.calls.clear();
  check(!failing.Prepare(next, true, bad), "tagging failure is latched");
  check(bad.calls.empty(), "latched failure makes no new tag calls");

  XessFgSubmission present_failure;
  Fake broken_present;
  check(present_failure.Prepare(first, true, broken_present), "frame prepared for failed present ID");
  broken_present.calls.clear();
  broken_present.fail = 12;
  check(!present_failure.BeforePresent(first, true, broken_present), "present ID failure refuses generation");
  check(broken_present.calls == std::vector<int>({10, 12}), "present ID failure makes no further SDK call");
  check(present_failure.failed() && present_failure.enabled(), "present ID failure requests proxy retirement");

  XessFgSubmission disable_failure;
  Fake broken_disable;
  check(disable_failure.Prepare(first, true, broken_disable) &&
        disable_failure.BeforePresent(first, true, broken_disable), "generation enabled before disable failure");
  broken_disable.fail = 11;
  check(!disable_failure.BeforePresent({}, false, broken_disable), "disable failure refuses the present");
  check(disable_failure.failed() && disable_failure.enabled(), "failed disable requests proxy retirement");

  XessFgSubmission lost;
  Fake removed;
  check(lost.Prepare(first, true, removed), "frame prepared before device loss");
  removed.calls.clear();
  lost.DeviceLost();
  check(!lost.BeforePresent(first, true, removed), "device loss prevents present ID");
  check(removed.calls.empty(), "device loss makes no SDK calls");

  // The proxy must relinquish generation before draining XeLL, and the old
  // reducer remains quiescent until the SDK has accepted XeLL's off mode.
  {
    using namespace mcla::gpu::latency;
    XellFgHandover handover;
    XellPacing pacing;
    XessFgSubmission frames;
    Fake sdk;
    std::vector<int> order;
    bool gpu_ready = false;
    pacing.Restart();
    handover.Request(true);
    auto step = [&](XellMode want) {
      return pacing.Update(want, false, XellPacing::Clock::time_point{},
          [&] { order.push_back(1); }, [&] { order.push_back(2); },
          [&](auto) { return gpu_ready ? XellPacing::Drain::kReady : XellPacing::Drain::kPending; },
          [&](XellMode mode, bool) { order.push_back(mode.enabled ? 3 : 6); return true; });
    };
    auto want = XellFgMode(true, handover.HoldForXell(), false, false, 60);
    check(!want.enabled && step(want) == XellPacing::Result::kUnchanged,
          "no XeLL enable before the other reducer acknowledges");
    check(handover.Quiesce([&] { order.push_back(0); return true; }), "old reducer acknowledges off");
    want = XellFgMode(true, handover.HoldForXell(), false, false, 60);
    check(step(want) == XellPacing::Result::kDraining && !pacing.OwnsPacing(),
          "XeLL enable waits for the GPU drain");
    gpu_ready = true;
    check(step(want) == XellPacing::Result::kSettled && pacing.OwnsPacing(),
          "XeLL owns pacing after the GPU drain and SDK mode change");
    check(frames.Prepare(first, true, sdk) && frames.BeforePresent(first, pacing.OwnsPacing(), sdk),
          "tagged frame enables generation with its present ID");
    order.push_back(4);
    handover.Request(false);
    int old_markers = 0;
    check(!handover.Marker([&] { ++old_markers; }), "stop request keeps the old reducer gated");
    check(!frames.BeforePresent({}, false, sdk) && !frames.enabled(),
          "generation is disabled before the XeLL drain");
    order.push_back(5);
    gpu_ready = false;
    check(step({}) == XellPacing::Result::kDraining && !pacing.SafeToRestore(),
          "the old reducer remains gated during the exit drain");
    gpu_ready = true;
    check(step({}) == XellPacing::Result::kSettled && pacing.SafeToRestore(),
          "the XeLL off mode is accepted after the exit drain");
    handover.ReleaseAfterXellDrain();
    check(handover.Marker([&] { ++old_markers; }) && old_markers == 1,
          "the old reducer resumes after XeLL is off");
    check(order == std::vector<int>({0, 1, 2, 2, 3, 4, 5, 1, 2, 2, 6}),
          "reducer, drain, XeLL, generation and restoration occur in order");
  }
  std::printf("XeSS FG submission: %d failure(s)\n", failures);
  return failures != 0;
}
