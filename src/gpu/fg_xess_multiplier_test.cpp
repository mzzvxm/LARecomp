#include "fg_xess_multiplier.h"
#include "fg_xess_probe.h"
#include "fg_xess_status.h"
#include "xess_sr_policy.h"
#include "latency_xell_pacing.h"

#include <cstdio>
#include <vector>

using mcla::gpu::XessFgMultiplier;
using Result = XessFgMultiplier::Result;

int main() {
  int failures = 0;
  const auto check = [&](bool ok, const char* message) {
    if (!ok) { std::printf("FAIL: %s\n", message); ++failures; }
  };
  check(!mcla::gpu::SkipAutomaticXess(false, true) && !mcla::gpu::SkipAutomaticXess(true, false) &&
        mcla::gpu::SkipAutomaticXess(true, true), "automatic XeSS is skipped only with the debug menu and switch");
  XessFgMultiplier state;
  std::vector<uint32_t> calls;
  bool ok = true;
  auto set = [&](uint32_t frames) { calls.push_back(frames); return ok; };
  check(state.Apply(2, false, set) == Result::kUnavailable && calls.empty(), "no SDK call without a cap");
  state.SetLimits(3, 1);
  check(state.maximum() == 2 && state.Apply(4, false, set) == Result::kApplied && calls.back() == 1 &&
        state.requested() == 4 && state.effective() == 2 && state.limited(), "driver override retains the saved choice");
  check(mcla::gpu::latency::XellFgCap(60, 30, 144, state.effective()) == 120,
        "XeLL uses the applied two-frame limit when a four-frame request is clamped");
  check(state.Apply(3, false, set) == Result::kUnchanged && calls.size() == 1 && state.limited(),
        "equal effective choice does not call the SDK again");
  check(!state.NeedsChange(3) && !state.NeedsChange(4), "a capped choice does not request another drain");
  state.SetLimits(3, 3);
  check(state.Apply(2, false, set) == Result::kApplied && calls.back() == 1, "initial count is explicit");
  check(state.reset_required(), "initial count requests history reset");
  state.PresentAcknowledged(state.reset_token());
  check(!state.reset_required(), "successful present clears history reset");
  check(state.NeedsChange(3) && !state.NeedsChange(2), "a new effective count requests a transition");
  check(state.Apply(3, false, set) == Result::kApplied && calls.back() == 2, "switch to 3x");
  check(mcla::gpu::latency::XellFgCap(60, 30, 144, state.effective()) == 180,
        "XeLL follows an applied three-frame limit");
  check(state.reset_required(), "count change requests history reset");
  check(state.Apply(4, false, set) == Result::kApplied && calls.back() == 3, "switch to 4x");
  check(mcla::gpu::latency::XellFgCap(60, 30, 144, state.effective()) == 240,
        "XeLL follows an applied four-frame limit");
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
  int waits = 0, applies = 0;
  const auto boundary = [&](bool changing, bool busy, bool wait_ok) {
    return mcla::gpu::ApplyXessMultiplierAfterDrain(changing, busy,
        [&] { ++waits; return wait_ok; }, [&] { ++applies; return true; });
  };
  check(boundary(true, true, true) && waits == 0 && applies == 0, "a busy drain defers the SDK count change");
  check(boundary(true, false, false) == false && waits == 1 && applies == 0, "a failed idle wait refuses the change");
  check(boundary(true, false, true) && waits == 2 && applies == 1, "a drained proxy applies the count once");
  check(boundary(false, true, true) && waits == 2 && applies == 2, "an unchanged effective count needs no drain");
  using mcla::gpu::XessFgReason;
  mcla::gpu::XessFgStatus facts;
  check(facts.Read().reason == XessFgReason::kUnknown, "unprobed FG stays unknown");
  facts.Set(XessFgReason::kProbing);
  check(facts.Read().reason == XessFgReason::kProbing && !facts.Read().running, "probe is pending");
  facts.Set(XessFgReason::kReady, 4, 2, 2);
  check(mcla::gpu::XessFgResting(facts.Read()), "an installed proxy that is not generating rests");
  facts.SetRunning(true);
  auto snapshot = facts.Read();
  check(snapshot.reason == XessFgReason::kReady && snapshot.device_max == 4 && snapshot.maximum == 2 &&
        snapshot.multiplier == 2 && snapshot.running, "ready status keeps the driver limit and actual count");
  check(!mcla::gpu::XessFgResting(snapshot), "a generating proxy does not rest");
  facts.SetRunning(false);
  check(!facts.Read().running && facts.Read().maximum == 2, "stopping keeps the known cap");
  facts.ClearEffective();
  check(!facts.Read().running && !facts.Read().multiplier && facts.Read().maximum == 2,
        "retiring the proxy clears its effective count but keeps its known cap");
  check(!mcla::gpu::XessFgResting(facts.Read()), "with no proxy installed nothing rests: it is still being set up");
  for (const auto reason : {XessFgReason::kWindows, XessFgReason::kD3d12, XessFgReason::kFiles,
                            XessFgReason::kLatency, XessFgReason::kDevice, XessFgReason::kDriver,
                            XessFgReason::kMemory, XessFgReason::kFailed, XessFgReason::kDeviceLost}) {
    facts.Set(reason);
    facts.SetRunning(true);
    check(facts.Read().reason == reason && !facts.Read().running &&
          *mcla::gpu::XessFgReasonText(reason), "refusal keeps its reason and cannot run");
  }
  facts.Set(XessFgReason::kUnknown);
  check(facts.Read().reason == XessFgReason::kUnknown && !facts.Read().maximum, "reset removes stale facts");
  facts.Set(XessFgReason::kMemory, 4, 2, 0, false);
  facts.Refuse(XessFgReason::kFailed);
  check(facts.Read().reason == XessFgReason::kMemory && facts.Read().maximum == 2, "retain specific refusal and cap");
  facts.Refuse(XessFgReason::kDeviceLost);
  check(facts.Read().reason == XessFgReason::kDeviceLost, "device loss replaces a previous refusal");
  for (const auto reason : {XessFgReason::kMemory, XessFgReason::kFailed, XessFgReason::kDevice,
                            XessFgReason::kDriver, XessFgReason::kLatency, XessFgReason::kFiles}) {
    facts.SetProbe(XessFgReason::kReady, 4, 4);
    facts.Set(XessFgReason::kProbing);
    check(facts.Read().capability == XessFgReason::kReady && facts.Read().maximum == 4,
          "an attempt leaves the verified capability and limit visible");
    facts.Set(reason);
    snapshot = facts.Read();
    check(snapshot.reason == reason && snapshot.capability == XessFgReason::kReady &&
          snapshot.maximum == 4 && !snapshot.running, "an attempt refusal preserves the verified capability");
    facts.ClearAttempt();
    snapshot = facts.Read();
    check(snapshot.reason == XessFgReason::kReady && snapshot.capability == XessFgReason::kReady &&
          snapshot.maximum == 4 && !snapshot.multiplier, "deselection permits a clean retry");
  }
  facts.SetProbe(XessFgReason::kDevice);
  facts.ClearAttempt();
  check(facts.Read().capability == XessFgReason::kDevice && facts.Read().reason == XessFgReason::kDevice,
        "a failed capability probe cannot be cleared into a ready device");
  facts.SetProbe(XessFgReason::kReady, 4, 4);
  facts.Refuse(XessFgReason::kDeviceLost);
  facts.ClearAttempt();
  check(mcla::gpu::XessProbedCapability(facts.Read()) == XessFgReason::kReady,
        "device loss keeps the verified capability for the next process");
  check(facts.Read().capability == XessFgReason::kDeviceLost && facts.Read().reason == XessFgReason::kDeviceLost,
        "device loss invalidates the capability and cannot be cleared by deselection");
  check(!mcla::gpu::MayClearXessAttempt(true, false) && !mcla::gpu::MayClearXessAttempt(true, true) &&
        !mcla::gpu::MayClearXessAttempt(false, true) && mcla::gpu::MayClearXessAttempt(false, false),
        "a failed attempt remains refused until deselection and proxy retirement");
  {
    int context = 1, creates = 0, queries = 0, destroys = 0;
    uint32_t maximum = 1;
    bool lost = false, lose_during_create = false, lose_during_query = false, give_context = true;
    auto create_result = XessFgReason::kReady, query_result = XessFgReason::kReady;
    auto destroy_result = XessFgReason::kReady;
    const auto run = [&] {
      return mcla::gpu::ProbeXessFg<int*>(
          [&](int*& out) { ++creates; out = give_context ? &context : nullptr; lost = lose_during_create; return create_result; },
          [&](int*, uint32_t& count) { ++queries; count = maximum; lost = lose_during_query; return query_result; },
          [&](int*) { ++destroys; return destroy_result; }, [&] { return lost; });
    };
    auto probed = run();
    check(probed.reason == XessFgReason::kReady && probed.maximum == 2 && !probed.running &&
          creates == 1 && queries == 1 && destroys == 1, "independent probe reports support without a proxy");
    query_result = XessFgReason::kDriver;
    check(run().reason == XessFgReason::kDriver && destroys == 2, "query refusal destroys the context");
    query_result = XessFgReason::kReady;
    maximum = 0;
    check(run().reason == XessFgReason::kDevice && destroys == 3, "zero interpolations are unsupported");
    create_result = XessFgReason::kDevice;
    check(run().reason == XessFgReason::kDevice && destroys == 4, "partial creation is destroyed on refusal");
    create_result = XessFgReason::kReady;
    destroy_result = XessFgReason::kFailed;
    check(run().reason == XessFgReason::kFailed, "destroy failure is reported");
    const auto before = creates;
    lost = true;
    check(run().reason == XessFgReason::kDeviceLost && creates == before, "device loss prevents SDK calls");
    lost = false;
    lose_during_create = true;
    const auto before_query = queries, before_destroy = destroys;
    check(run().reason == XessFgReason::kDeviceLost && queries == before_query && destroys == before_destroy,
          "loss during creation makes no later SDK calls");
    lost = false; lose_during_create = false; lose_during_query = true;
    check(run().reason == XessFgReason::kDeviceLost && destroys == before_destroy,
          "loss during the query prevents destruction");
    lost = false; lose_during_query = false; give_context = false;
    const auto last_queries = queries;
    check(run().reason == XessFgReason::kFailed && queries == last_queries,
          "a successful create without a context is refused");
  }
  std::printf("XeSS FG multiplier: %d failure(s)\n", failures);
  return failures != 0;
}
