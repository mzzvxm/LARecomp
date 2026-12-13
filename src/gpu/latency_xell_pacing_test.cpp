#include "latency_xell_pacing.h"
#include "latency_xell_status.h"
#include "fg_xess_status.h"
#include "frame_generation_switch.h"
#include "present_rules.h"
#include "../mc_engine/hooks/frame_pacing_rules.h"

#ifdef LARECOMP_XESS_ENABLED
#include "latency_xell_context.h"
#endif

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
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

void CheckXellFacts() {
  using namespace mcla::gpu::latency;
  Check(XellFgProbeAccepted(true, XellReason::kDevice) && XellFgProbeAccepted(false, XellReason::kFailed) &&
        !XellFgProbeAccepted(false, XellReason::kDevice) && !XellFgProbeAccepted(false, XellReason::kDriver),
        "a definite XeLL device or driver refusal does not establish capability");
  XellFgProbeState probe;
  Check(!probe.Read(), "XeLL FG runtime probe starts unknown");
  probe.Publish(true);
  probe.Publish(false);
  Check(probe.Read() == true, "a later failed attempt cannot erase a successful XeLL runtime probe");
  probe.Reset();
  probe.Publish(false);
  probe.Publish(true);
  Check(probe.Read() == true, "a successful probe can replace an earlier file refusal");
  probe.Reset();
  Check(!probe.Read(), "a new device starts with an unknown XeLL runtime probe");
  Check(XellFgUsable(true, false, false), "retained XeLL context can serve frame generation during a drain");
  Check(!XellFgUsable(false, false, false) && !XellFgUsable(true, true, false) &&
        !XellFgUsable(true, false, true), "missing, stopped or failed XeLL cannot serve frame generation");
  Check(!XellNeedsPassThrough(false, false) && XellNeedsPassThrough(false, true) &&
        XellNeedsPassThrough(true, false), "FG context is available without the debug switch");
  mcla::gpu::XessFgStatus fg_status;
  fg_status.SetProbe(mcla::gpu::XessFgReason::kReady, 2, 2);
  fg_status.Refuse(mcla::gpu::XessFgReason::kFailed);
  Check(XellNeedsPassThrough(false, fg_status.Read()),
        "a refused attempt keeps pass-through for the verified device");
  fg_status.Refuse(mcla::gpu::XessFgReason::kDeviceLost);
  Check(!XellNeedsPassThrough(false, fg_status.Read()),
        "a lost device cannot use its earlier pass-through capability");
  Check(XellStandaloneListed(XellReason::kPending) && XellStandaloneListed(XellReason::kDisplay) &&
        XellStandaloneListed(XellReason::kReady) && !XellStandaloneListed(XellReason::kNeedsFg),
        "standalone XeLL row includes pending and refused Intel devices");
  Check(XellProbeResult(XellReason::kUnknown, true, false, XellReason::kDriver) == XellReason::kDriver,
        "a runtime refusal is retained when an Intel adapter name is inconclusive");
  Check(XellProbeResult(XellReason::kUnknown, true, true, XellReason::kFailed) == XellReason::kDevice &&
        XellProbeResult(XellReason::kUnknown, false, true, XellReason::kFailed) == XellReason::kReady,
        "an unsupported Intel name reports a stable device refusal with a pass-through context");
  Check(XellProbeResult(XellReason::kDevice, true, false, XellReason::kFiles) == XellReason::kDevice,
        "an unsupported Intel device remains refused when pass-through is unavailable");
  Check(XellProbeResult(XellReason::kNeedsFg, true, false, XellReason::kDriver) == XellReason::kNeedsFg,
        "a non-Intel adapter requires frame generation for XeLL");
  Check(ResolveXellReason(XellReason::kUnknown, false, false, false) == XellReason::kUnknown,
        "an unprobed reducer stays unknown");
  Check(ResolveXellReason(XellReason::kReady, false, false, false) == XellReason::kReady,
        "an unknown output keeps a supported context ready");
  Check(ResolveXellReason(XellReason::kReady, true, false, false) == XellReason::kDisplay,
        "a cross-adapter output is refused");
  Check(ResolveXellReason(XellReason::kReady, true, true, false) == XellReason::kReady,
        "a neutral supported context is ready even before pacing is enabled");
  Check(ResolveXellReason(XellReason::kReady, true, true, true) == XellReason::kFailed,
        "a failed reducer is unavailable");
  Check(ResolveXellReason(XellReason::kDisplayUnknown, false, false, false) == XellReason::kReady,
        "a legacy unknown-display reason cannot disable a supported reducer");
  for (const auto reason : {XellReason::kWindows, XellReason::kD3d12, XellReason::kNeedsFg,
                            XellReason::kDevice, XellReason::kDriver, XellReason::kFiles,
                            XellReason::kDisplay, XellReason::kFailed,
                            XellReason::kPending}) {
    Check(ResolveXellReason(reason, true, true, false) == reason && *XellReasonText(reason),
          "a refusal keeps a player-readable reason");
  }
}

void CheckFrameGenerationHandover() {
  mcla::gpu::latency::XellFgHandover handover;
  int calls = 0;
  const auto disable = [&](bool succeeds) { ++calls; return succeeds; };
  Check(!handover.Requested() && !handover.Ready(), "no handover is requested initially");
  handover.Request(true);
  Check(handover.Requested() && !handover.Ready(), "the render thread waits for the update thread");
  Check(!handover.Quiesce([&] { return disable(false); }) && !handover.Ready(),
        "a refused disable cannot acknowledge the handover");
  Check(handover.Quiesce([&] { return disable(true); }) && handover.Ready() && calls == 2,
        "only a successful disable acknowledges the handover");
  handover.Request(true);
  Check(handover.Ready(), "steady render boundaries keep the acknowledged ticket");
  Check(handover.Quiesce([&] { return disable(true); }) && calls == 2,
        "steady update frames do not disable the reducer again");
  handover.Request(false);
  handover.ReleaseAfterXellDrain();
  Check(!handover.Ready() && !handover.Requested(), "leaving the proxy restores the saved reducer");
  handover.Request(true);
  Check(!handover.Quiesce([&] {
    handover.Request(false);
    handover.Request(true);
    return disable(true);
  }) && !handover.Ready(), "an old disable cannot acknowledge a new request");
  Check(handover.Quiesce([&] { return disable(true); }) && handover.Ready(),
        "the new request is acknowledged by its own disable");
  handover.Request(false);
  handover.ReleaseAfterXellDrain();
  const int before = calls;
  Check(!handover.Quiesce([&] { return disable(true); }) && calls == before,
        "no disable is called without a request");
  handover.Request(true);
  Check(handover.Quiesce([] { return true; }) && handover.Ready(),
        "a device without another reducer can acknowledge immediately");
  handover.Invalidate();
  Check(handover.Requested() && !handover.Ready(), "a reducer change invalidates the acknowledgment");
  Check(handover.Quiesce([&] { return disable(true); }) && handover.Ready(),
        "the new reducer must acknowledge its own disable");
  handover.Block();
  handover.ReleaseAfterXellDrain();
  Check(!handover.Ready() && !handover.Quiesce([&] { return disable(true); }),
        "a previous reducer that refused to stop prevents the handover");
  const int before_fallback = calls;
  Check(handover.Marker([&] { ++calls; }) && calls == before_fallback + 1,
        "a blocked handover leaves the old reducer's markers active");
  handover.Reset();
  Check(!handover.Requested() && !handover.Ready(), "a new session clears the old block");
  bool active = true;
  int driver_calls = 0;
  const auto amd = [&](bool initialized, bool succeeds) {
    return mcla::gpu::latency::DisableAntiLagForXell(initialized, active, [&] {
      ++driver_calls;
      return succeeds;
    });
  };
  Check(!amd(true, false) && active && driver_calls == 1,
        "a refused Anti-Lag disable keeps its previous mode");
  Check(amd(true, true) && !active && driver_calls == 2,
        "Anti-Lag is acknowledged only after the driver accepts off");
  Check(amd(false, false) && driver_calls == 2, "an uninitialized Anti-Lag has no driver call");
  active = true;
  Check(mcla::gpu::latency::DisableAntiLag(true, active, [&] { ++driver_calls; return false; }) &&
        !active && driver_calls == 3, "ordinary Anti-Lag off preserves its previous result on update failure");
  active = true;
  Check(!amd(true, false) && active && driver_calls == 4,
        "the XeLL handover still reports a refused Anti-Lag update");
  mcla::gpu::latency::XellFgHandover refused;
  refused.Request(true);
  Check(!refused.Quiesce([&] { refused.Block(); return false; }) && !refused.Ready() &&
        refused.Marker([&] { ++driver_calls; }),
        "a refused disable restores the old marker path and never acknowledges XeLL");
}

void CheckFrameGenerationDecision() {
  using namespace mcla::gpu::latency;
  XellFgHandover h;
  uint64_t now = 100, retry = 0;
  int disables = 0, held = 0, normal = 0, reports = 0, applied = 0;
  bool succeeds = false, busy = true;
  auto frame = [&] { h.Frame(now, retry, 10, [&] { ++disables; return succeeds; },
      [&] { return busy; }, [&](bool) { ++reports; }, [&] { ++applied; },
      [&] { ++held; }, [&] { ++normal; }); };
  Check(!h.CanUpdate(false) && h.CanUpdate(true), "only a counting live reducer updates");
  frame();
  Check(normal == 1 && disables == 0, "without a request the ordinary frame runs");
  h.Request(true);
  frame();
  Check(disables == 1 && reports == 1 && normal == 2 && !h.Ready(),
        "a busy reducer keeps ordinary pacing without acknowledging");
  ++now;
  frame();
  Check(disables == 1 && normal == 3, "the retry deadline prevents another driver call");
  now = retry;
  succeeds = true;
  frame();
  frame();
  Check(disables == 2 && applied == 1 && held == 2 && normal == 3 && h.Ready(),
        "acknowledged frames never run the ordinary reducer again");
  h.Invalidate();
  frame();
  h.Invalidate();
  frame();
  Check(disables == 4 && applied == 3 && held == 4,
        "each reducer transition requires its own acknowledgement");
  h.Stop();
  frame();
  Check(!h.CanUpdate(true) && normal == 3 && held == 4, "device loss suppresses every update");
  h.Reset();
  frame();
  Check(h.CanUpdate(true) && normal == 4, "a new session restores ordinary updates");
  h.RequestWithCounting(true, false);
  Check(h.Ready(), "a device without a reducer acknowledges immediately");
  h.Reset();
  h.Request(true);
  succeeds = busy = false;
  frame();
  Check(!h.Ready() && reports == 2 && normal == 5, "a refused disable blocks XeLL and keeps ordinary pacing");
}

void CheckInitialFrameHandover() {
  const auto request = [](bool proxy, bool guest, bool wanted = true, bool fixed = false, bool failed = false) {
    return mcla::gpu::XellHandoverRequested(proxy, guest, wanted, fixed, failed);
  };
  Check(!request(true, false), "a proxy installed during loading keeps the old reducer until the first guest frame");
  Check(request(true, true), "a proxy with a guest frame requests the handover");
  Check(!request(false, true), "removing the proxy releases the handover request");
  Check(!request(true, true, true, true, false), "fixed-step frames do not hold the old reducer off");
  Check(!request(true, true, false, false, false), "a suspended proxy does not request XeLL pacing");
  Check(!request(true, true, true, false, true), "a failed XeLL session does not request ownership");
  Check(!mcla::gpu::KeepXellChainDrain(true, false), "a canceled switch clears its chain drain");
  Check(mcla::gpu::KeepXellChainDrain(true, true), "a pending switch keeps its chain drain");
}

void CheckFrameGenerationPacing() {
  using namespace mcla::gpu::latency;
  XellFgHandover handover;
  handover.Request(true);
  Check(XellFgMode(true, handover.Ready(), false, false, 60) == XellMode{},
        "frame generation cannot enable XeLL before the old reducer acknowledges");
  Check(handover.Quiesce([] { return true; }), "the old reducer can acknowledge");
  Check(XellFgMode(true, handover.Ready(), false, false, 60) == XellMode{true, 16667},
        "the acknowledged proxy requests XeLL pacing with the game cap");
  Check(XellFgMode(false, true, false, false, 60) == XellMode{} &&
        XellFgMode(true, true, true, false, 60) == XellMode{} &&
        XellFgMode(true, true, false, true, 60) == XellMode{},
        "a stop, fixed-step capture or failure asks for XeLL off");
  Check(XellFgCap(75, 30, 144, 2) == 150 && XellFgCap(0, 30, 144, 4) == 0 &&
        XellFgCap(-1, 30, 144, 2) == 138 && XellFgCap(-1, 30, 60, 3) == 90 &&
        XellFgCap(-1, 30, 0, 4) == 120 && XellFgCap(-1, 30, 240, 4) == 232 &&
        XellFgCap(999999, 30, 144, 4) == 1000000,
        "frame generation translates rendered caps and half-display to displayed rates");

  Check(handover.HoldForXell(), "the acknowledged handover holds the old reducer off");
  handover.Request(false);
  int markers = 0;
  Check(handover.MustKeepOff() && !handover.Marker([&] { ++markers; }),
        "a stop request cannot restore the old reducer before XeLL drains");
  handover.Block();
  Check(handover.MustKeepOff() && !handover.Marker([&] { ++markers; }),
        "a failed handover cannot restore markers while XeLL may still run");
  handover.ReleaseAfterXellDrain();
  Check(!handover.MustKeepOff() && handover.Marker([&] { ++markers; }) && markers == 1,
        "the old reducer is restored only after the XeLL drain");
  Check(!handover.HoldForXell(), "a blocked handover cannot take XeLL ownership again");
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

void CheckExplicitOwnerTransitions() {
  Fixture f;
  mcla::gpu::latency::XellPacingState state;
  state.SetEnabled(true);
  Check(state.Enabled() && !state.OwnsPacing(), "XeLL can run without owning pacing");
  state.Stop();
  Check(!state.Enabled(), "stopping clears the published low-latency mode");
  const XellMode game{true, 0, 0, false};
  const XellMode xell_uncapped{true, 0, 0, true};
  const XellMode xell_capped{true, 16667, 0, true};
  Check(StandaloneXellMode(true, true, false, false, 60, false) == game &&
        StandaloneXellMode(true, true, false, false, 144, false) == game,
        "live game cap changes leave XeLL uncapped");
  Check(StandaloneXellMode(true, true, false, false, 60, true) == xell_capped,
        "the fallback gives the requested cap and ownership to XeLL");
  mc::pacing::rules::Plan plan;
  plan.latency = 20;
  const auto first = mc::pacing::rules::Advance(plan, 100, 10, 1);
  const auto missed = mc::pacing::rules::Advance(plan, 125, 10, 1);
  Check(first == 0 && missed == 25 && plan.target == 145,
        "the game step follows the planned interval when the cap is missed");
  Check(mc::pacing::rules::Advance(plan, 126, 20, 1) == 20 && plan.target == 165,
        "a live lower cap changes the next planned interval while XeLL stays uncapped");
  Check(f.Step(game) == Result::kSettled && !f.pacing.OwnsPacing(),
        "low latency can be enabled while the game owns pacing");
  f.pending_deadline = true;
  Check(f.Step(xell_uncapped) == Result::kSettled && f.pacing.OwnsPacing() && !f.pending_deadline,
        "even uncapped ownership takeover retires the pending deadline");
  f.pending_deadline = true;
  Check(f.Step(game) == Result::kSettled && !f.pacing.OwnsPacing() && !f.pending_deadline,
        "returning ownership to the game retires pending deadlines");
  f.gpu_busy = true;
  Check(f.Step(xell_capped) == Result::kDraining, "takeover waits for the drain");
  f.pending_deadline = true;
  f.gpu_busy = false;
  Check(f.Step(xell_capped) == Result::kSettled && f.pacing.OwnsPacing() && !f.pending_deadline,
        "a deadline arriving during the drain is retired before takeover");
  f.accept_mode = false;
  Check(f.Step(game) == Result::kRefused && !f.pacing.OwnsPacing(),
        "a refused mode does not publish a second pacing owner");
  f.accept_mode = true;
  Check(f.Step(xell_uncapped) == Result::kSettled && f.replacements == 1 && f.pacing.OwnsPacing(),
        "after refusal a replacement context can take ownership");
  Fixture raced;
  raced.Step(game);
  raced.gpu_busy = true;
  Check(raced.Step(xell_uncapped) == Result::kDraining, "ownership change begins a drain");
  raced.pending_deadline = true;
  Check(raced.Step(game) == Result::kDraining && !raced.pending_deadline,
        "reversing the request during a drain still retires a racing deadline");
  raced.gpu_busy = false;
  Check(raced.Step(game) == Result::kSettled && !raced.pacing.OwnsPacing(),
        "a canceled ownership change settles with the game owner");
}

void CheckRestoreGate() {
  using namespace mcla::gpu::latency;
  Fixture f;
  XellFgHandover h;
  h.RequestWithCounting(true, false);
  f.Step(XellMode{true, 16667});
  RequestFgHandover(h, f.pacing, false, true, false, true);
  Check(h.MustKeepOff(), "the old reducer stays off while the XeLL mode may still be active");
  f.gpu_busy = true;
  Check(f.Step({}) == Result::kDraining, "returning to the old reducer waits for GPU work");
  f.now += std::chrono::seconds(1);
  f.gpu_busy = false;
  f.Step({});
  RequestFgHandover(h, f.pacing, false, true, false, true);
  Check(!h.MustKeepOff() && f.now < XellPacing::Clock::time_point{} + XellPacing::kDrainLimit,
        "the old reducer resumes after the XeLL mode is off within the drain budget");
}

void CheckProxyFallbackSequence() {
  using namespace mcla::gpu::latency;
  Fixture f;
  XellFgHandover h;
  bool chain_drain = false;
  const auto update = [&](bool requested, bool fixed, bool pending) {
    chain_drain = mcla::gpu::KeepXellChainDrain(chain_drain, pending);
    const bool want = mcla::gpu::XellHandoverRequested(true, true, requested && !chain_drain, fixed, false);
    RequestFgHandover(h, f.pacing, want, true, f.pacing.Draining(), true);
    if (want) h.Quiesce([] { return true; });
    f.Step(XellFgMode(want, h.HoldForXell(), fixed, false, 60));
    RequestFgHandover(h, f.pacing, want, true, f.pacing.Draining(), true);
  };
  update(true, false, false);
  Check(f.pacing.OwnsPacing() && h.MustKeepOff(), "the proxy can hand pacing to XeLL");
  update(true, true, false);
  Check(!f.pacing.OwnsPacing() && !h.MustKeepOff(), "fixed-step frames return the old reducer after draining");
  update(true, false, false);
  Check(f.pacing.OwnsPacing() && h.MustKeepOff(), "XeLL resumes after fixed-step capture");
  chain_drain = true;
  update(true, false, false);
  Check(!chain_drain && f.pacing.OwnsPacing(), "a canceled chain switch does not strand the proxy");
}

void CheckUnavailableFallback() {
  using namespace mcla::gpu::latency;
  Fixture f;
  XellPacingState state;
  XellFgHandover h;
  h.RequestWithCounting(true, false);
  f.Step(XellMode{true, 16667});
  f.accept_mode = false;
  Check(f.Step({}) == Result::kRefused, "the XeLL disable can be refused");
  auto context = std::make_shared<int>(1);
  std::shared_ptr<int> retiring;
  Check(!RetireUnavailableXell(f.pacing, state, true, context, true, true, retiring),
        "the proxy must release the XeLL context before fallback");
  Check(!RetireUnavailableXell(f.pacing, state, true, context, false, false, retiring),
        "GPU work must finish before fallback");
  Check(!RetireUnavailableXell(f.pacing, state, false, context, false, true, retiring),
        "in-flight XeLL calls must finish before fallback");
  auto retained = context;
  Check(!RetireUnavailableXell(f.pacing, state, true, context, false, true, retiring),
        "a retained context cannot be retired by the old reducer");
  retained.reset();
  Check(RetireUnavailableXell(f.pacing, state, true, context, false, true, retiring) && !context && retiring,
        "a failed context is retired after proxy and GPU work finish");
  retiring.reset();
  int attempts = 0;
  bool active = false;
  const auto create = [&] { ++attempts; return std::make_shared<int>(attempts + 1); };
  Check(EnsureProxyXell(context, active, create, [] { return true; }, [&] { active = true; }) &&
        context && *context == 2 && attempts == 1,
        "after a refused mode the next selection creates a fresh context");
  context.reset(); active = false;
  Check(!EnsureProxyXell(context, active, create, [] { return false; }, [&] { active = true; }) && !context,
        "a failed attach leaves no context to block a later retry");
  Check(EnsureProxyXell(context, active, create, [] { return true; }, [&] { active = true; }) && attempts == 3,
        "the next selection retries after a failed attach");
  context.reset(); active = false;
  RequestFgHandover(h, f.pacing, false, true, false, bool(context));
  Check(!h.MustKeepOff(), "the old reducer resumes after the failed context is retired");
  int ordinary = 0;
  uint64_t retry = 0;
  h.Frame(1, retry, 1, [] { return true; }, [] { return false; }, [](bool) {}, [] {}, [] {},
          [&] { ++ordinary; });
  Check(ordinary == 1, "a failed XeLL mode runs the old reducer on the next frame");
}

void CheckModes() {
  Check(StandaloneXellMode(true, true, false, false, 60, true) == XellMode{true, 16667},
        "60 FPS uses a minimum interval in microseconds");
  Check(StandaloneXellMode(true, true, false, false, 120, true) == XellMode{true, 8334},
        "120 FPS rounds the minimum interval up");
  Check(StandaloneXellMode(true, true, false, false, 0, true) == XellMode{true, 0},
        "uncapped keeps XeLL enabled without its cap");
  Check(StandaloneXellMode(true, true, false, false, -1, true) == XellMode{true, 0} &&
        StandaloneXellMode(true, true, false, false, 1'000'001, true) == XellMode{true, 1},
        "negative overrides are uncapped and very high caps still use a positive interval");
  Check(StandaloneXellMode(true, true, true, false, 60, false) == XellMode{},
        "fixed-step capture owns its own timing");
  Check(StandaloneXellMode(true, true, false, true, 60, false) == XellMode{},
        "the current frame-generation provider owns its timing");
  Check(StandaloneXellMode(false, true, false, false, 60, false) == XellMode{},
        "an ineligible output cannot use standalone XeLL");
  Check(StandaloneXellMode(true, false, false, false, 60, false) == XellMode{},
        "the player can keep ordinary pacing");
  using mcla::gpu::PresentTopology;
  using mcla::gpu::latency::StandaloneXellEligible;
  Fixture f;
  const auto mode = [](PresentTopology topology) {
    return StandaloneXellMode(StandaloneXellEligible(true, true, topology, false, false), true, false, false, 60, true);
  };
  Check(f.Step(mode(PresentTopology::kUnknown)) == Result::kSettled && f.pacing.OwnsPacing(),
        "an unknown output starts standalone XeLL");
  Check(f.Step(mode(PresentTopology::kSameAdapter)) == Result::kUnchanged && f.pacing.OwnsPacing(),
        "a confirmed output preserves pacing");
  Check(f.Step(mode(PresentTopology::kUnknown)) == Result::kUnchanged && f.pacing.OwnsPacing(),
        "an output becoming unknown does not stop pacing");
  Check(f.Step(mode(PresentTopology::kCrossAdapter)) == Result::kSettled && !f.pacing.OwnsPacing(),
        "a confirmed cross-adapter output stops pacing");
  Check(!StandaloneXellEligible(false, true, PresentTopology::kUnknown, false, false) &&
        !StandaloneXellEligible(true, false, PresentTopology::kUnknown, false, false) &&
        !StandaloneXellEligible(true, true, PresentTopology::kUnknown, true, false) &&
        !StandaloneXellEligible(true, true, PresentTopology::kUnknown, false, true),
        "unknown output cannot bypass adapter, chain, wrapper or failure checks");
}

void CheckHandover() {
  Fixture f;
  constexpr XellMode capped{true, 16667};
  Check(f.pacing.SafeToRestore(), "an idle XeLL context permits restoring the old reducer");
  f.driver_busy = f.gpu_busy = true;
  Check(f.Step(capped) == Result::kDraining && !f.pacing.OwnsPacing(),
        "the ordinary owner remains while a driver call is in flight");
  Check(!f.pacing.SafeToRestore(), "a drain in progress cannot restore the old reducer");
  f.driver_busy = false;
  Check(f.Step(capped) == Result::kDraining && f.mode_calls.empty() &&
            f.retired_deadlines == 1 && f.drain_starts == 1,
        "GPU completion is also required and the old deadline retires once");
  f.gpu_busy = false;
  f.pending_deadline = true;  // A swap already in flight when the planner stopped.
  Check(f.Step(capped) == Result::kSettled && f.pacing.OwnsPacing() &&
            f.mode_calls == std::vector{capped} && !f.pending_deadline && f.retired_deadlines == 2,
        "a deadline staged during the drain cannot survive takeover");
  Check(!f.pacing.SafeToRestore(), "XeLL ownership keeps the old reducer off");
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
  Check(f.pacing.SafeToRestore(), "a completed disable permits restoring the old reducer");
}

void CheckFrameOwners() {
  using mcla::gpu::latency::XellPacingState;
  XellPacingState state;
  XellPacing controller;
  bool game_paced = false;
  state.Emit({2, 0, 0}, mcla::gpu::latency::FramePhase::kSleep, true, game_paced, [] { return false; });
  state.Emit({2, 0, 0}, mcla::gpu::latency::FramePhase::kSimulationStart, true, game_paced, [] { return false; });
  Check(!state.Failed() && state.TakeMarkerFailures() == 2,
        "sleep and marker failures are counted when the game owns pacing");
  controller.Restart();
  constexpr XellMode capped{true, 16667};
  constexpr XellPacing::Clock::time_point now{};
  const auto poll = [&](Drain completion) {
    const auto result = controller.Update(capped, false, now, [&] {
      state.SetDraining(true);
    }, [] {}, [&](auto) { return completion; }, [](XellMode, bool) { return true; });
    if (result == Result::kSettled) {
      state.SetOwner(controller.OwnsPacing());
      state.SetDraining(false);
    }
    return result;
  };

  const auto frame = [&](bool sleep_result, bool expect_planner, bool expect_xell, const char* name) {
    bool paced = false;
    int xell_waits = 0;
    if (state.OwnsPacing()) {
      state.Emit({1, 0, 0}, mcla::gpu::latency::FramePhase::kSleep, /*allow_pacing=*/true, paced, [&] {
        xell_waits += sleep_result;
        return sleep_result;
      });
    }
    const bool planner = !state.BlocksSchedule();
    const int ordinary_waits = planner || !paced;
    Check(planner == expect_planner && paced == expect_xell &&
          xell_waits + ordinary_waits == 1 && (!planner || ordinary_waits), name);
  };

  frame(true, true, false, "ordinary frame arms the planner");
  Check(poll(Drain::kPending) == Result::kDraining, "request begins draining");
  frame(true, false, false, "drain blocks scheduling and keeps the ordinary limiter");
  Check(poll(Drain::kReady) == Result::kSettled, "the drain settles before taking ownership");
  frame(true, false, true, "XeLL owns the frame and the planner stays off");
  frame(false, false, false, "failed XeLL sleep restores the limiter for that frame");
  Check(state.Failed(), "sleep failure is published to the renderer");
  controller.Stop();
  state.Stop();
  Check(!state.OwnsPacing(), "device-loss stop clears the published owner");
  frame(true, true, false, "ordinary pacing and scheduling resume after stop");
}

// The frame fixture drives the controller without starting the game. Pin the
// call sites where the renderer, guest and native adapter consume its decisions.
std::string ReadSource(const std::filesystem::path& path) {
  std::ifstream file(path);
  if (!file) {
    ++failures;
    std::printf("FAIL: cannot open %s\n", path.string().c_str());
    return {};
  }
  return {std::istreambuf_iterator<char>(file), {}};
}

std::string_view Between(std::string_view source, std::string_view first, std::string_view last) {
  const auto begin = source.find(first);
  if (begin == std::string_view::npos) return {};
  const auto end = source.find(last, begin + first.size());
  if (end == std::string_view::npos) return {};
  return source.substr(begin, end - begin);
}

void CheckPacingWiring(const std::filesystem::path& src) {
  const auto has = [](std::string_view body, std::string_view statement, const char* name) {
    Check(body.find(statement) != std::string_view::npos, name);
  };
  const auto latency = ReadSource(src / "gpu/latency.cpp");
  const auto raw_marker = latency.find("reducer->SetMarker(");
  Check(raw_marker != std::string::npos && latency.find("reducer->SetMarker(", raw_marker + 1) == std::string::npos,
        "every old-reducer marker goes through the in-flight gate");
  const auto update = Between(latency, "void OnFrameStart()", "void OnGuestSwap()");
  has(update, "m.xell_fg_handover.CanUpdate(", "stopped sessions cannot enter the update decision");
  has(update, "m.xell_fg_handover.Frame(", "the update thread uses the handover decision");
  has(update, "reducer->DisableForXell()", "the handover waits for the reducer to turn off");
  has(update, "m.ring_marked[id % kRing].store(false", "a quiesced frame carries no old markers");
  has(Between(latency, "bool XellBlocksSchedule()", "bool XellPacedUpdate()"),
      "return M().xell_state.BlocksSchedule();", "schedule queries use the published owner and drain");
  const auto emit = Between(latency, "bool SendXell(", "uint64_t Pair(");
  has(emit, "m.xell_state.Emit(id, phase, allow_pacing, xell_update_paced,",
      "the reducer publishes the actual sleep result to the update latch");
  has(emit, "return reducer->Emit(id, phase);", "the sleep latch gets the driver's result");
  const auto stream = Between(latency, "bool UseStreamline(bool on)", "void RearmDriver()");
  has(stream,
      "m.xell_fg_handover.Block();", "a refused previous-reducer disable blocks XeLL");
  const auto first_invalidate = stream.find("m.xell_fg_handover.Invalidate();");
  const auto second_invalidate = first_invalidate == std::string::npos ? std::string::npos
      : stream.find("m.xell_fg_handover.Invalidate();", first_invalidate + 1);
  Check(first_invalidate != std::string::npos && second_invalidate != std::string::npos,
        "reducer replacement invalidates both before and after the swap");
  has(Between(latency, "void Initialize(Device&", "bool Shutdown(ShutdownMode"),
      "m.xell_fg_handover.Reset();", "initialization resets the handover");
  has(Between(latency, "void Initialize(Device&", "bool Shutdown(ShutdownMode"),
      "m.xell_fg_probe.Reset();", "a new device resets the XeLL probe");
  Check(Between(latency, "bool Shutdown(ShutdownMode", "bool UseStreamline(").find("m.xell_fg_probe.Reset();") == std::string_view::npos,
        "shutdown retains the verified XeLL probe for machine facts");
  has(Between(latency, "void RequestXellFgHandover(bool", "bool XellFgHandoverReady()"),
      "RequestFgHandover(m.xell_fg_handover, m.xell_pacing, wanted, counting,",
      "a missing reducer can acknowledge the request immediately");
  const auto stop = Between(latency, "void StopXellFrames()", "bool PollXellPacing(");
  has(stop, "m.xell_state.Stop();", "StopXellFrames clears published ownership");
  has(stop, "m.xell_pacing.Stop();", "StopXellFrames stops the controller");
  const auto poll = Between(latency, "bool PollXellPacing(", "void ReleaseXell()");
  has(poll, "StandaloneXellEligible(m.xell_standalone, !chain.empty(), chain.present_topology()",
      "standalone pacing uses the tested display eligibility rule");
  has(poll, "XellFgMode(xess_requested, m.xell_fg_handover.HoldForXell()",
      "the proxy requests XeLL only after acknowledgement");
  has(poll, "!chain.using_xess_proxy() || suspend_xess()",
      "generation is suspended before a XeLL drain");
  const auto retire = poll.find("if (chain.using_xess_proxy()) retire_deadline();");
  const auto suspend = poll.find("!chain.using_xess_proxy() || suspend_xess()");
  Check(retire != std::string::npos && suspend != std::string::npos && retire < suspend,
        "a deferred present completes before generation is suspended");

  const auto renderer = ReadSource(src / "gpu/renderer.cpp");
  const auto chain = ReadSource(src / "gpu/swap_chain.cpp");
  Check(renderer.find("xess_present_multiplier") == std::string::npos &&
        chain.find("xess_present_multiplier_") == std::string::npos,
        "XeSS pacing does not publish an unused Vulkan present multiplier");
  has(poll, "chain.XessConfiguredMultiplier()", "XeLL uses the applied XeSS multiplier");
  has(Between(chain, "static bool Release(std::unique_ptr<XessProxy>&", "static std::unique_ptr<XessProxy> Prepare("),
      "!latency::XellProxyCallsRetired()", "shutdown retains the proxy if a XeLL call has not returned");
  has(Between(renderer, "void Renderer::ExecutePresent(PresentSource", "void Renderer::ExecutePresentGenerated("),
      "latency::RequestXellFgHandover(XellHandoverRequested(",
      "each present updates the latency handover request");
  for (const auto& [begin, end] : {std::pair{"bool Renderer::RebuildSwapChain()", "#if defined(_WIN32)"},
       std::pair{"bool Renderer::MaybeForceSwapChainLoss()", "bool Renderer::RecoverSwapChain()"},
       std::pair{"bool Renderer::RecoverSwapChain()", "bool Renderer::ApplyHdrSetting()"},
       std::pair{"bool Renderer::SwitchHdr(", "void Renderer::ExecutePresent("},
       std::pair{"bool Renderer::ApplyFrameGenerationSetting()", "bool Renderer::DrainXellForChainChange()"}}) {
    has(Between(renderer, begin, end), "DrainXellForChainChange()",
        "chain replacement requests a XeLL drain first");
  }
  const auto present = Between(renderer, "void Renderer::ExecutePresent(PresentSource",
                               "void Renderer::ExecutePresentGenerated(");
  const auto tag = present.find("swap_chain_.TagXessFrame(list, xess_inputs_, xell.id);");
  const auto submit = present.find("frames_.Submit(", tag);
  Check(tag != std::string::npos && submit != std::string::npos && tag < submit,
        "the matched frame is tagged before its command list is submitted");
  const auto actual_present = Between(renderer, "void Renderer::PresentNow(", "void Renderer::ReportDroppedPresents(");
  const auto id = actual_present.find("swap_chain_.BeforeXessPresent(xell_frame, xess_ready)");
  const auto call = actual_present.find("swap_chain_.Present(", id);
  Check(id != std::string::npos && call != std::string::npos && id < call,
        "the matching frame ID is submitted before the actual present");

  const auto adapter = ReadSource(src / "gpu/latency_d3d12.cpp");
  has(adapter, "DisableAntiLagForXell(", "Anti-Lag reports a refused disable to the handover");
  has(Between(adapter, "static std::shared_ptr<XellReducer> Create(", "void* Context()"),
      "StartXellContext(api, device)", "the native adapter starts contexts in pass-through");
  has(Between(adapter, "std::shared_ptr<XellReducer> CreateReplacement()", "private:"),
      "Create(device_.Get(), api_, why, result)", "replacement uses the same context creation path");
  has(Between(adapter, "bool DrainGpu(", "CreateReplacement()"),
      "ReadXellFence(drain_->GetCompletedValue())", "the native drain checks device removal");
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
  Check(!f.pacing.SafeToRestore(), "a refused disable cannot prove the old reducer is safe to restore");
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
  const auto provider_mode = StandaloneXellMode(true, true, false, true, 60, false);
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
    Check(!f.pacing.SafeToRestore(), "a failed drain cannot prove XeLL has stopped");
  }
}

#ifdef LARECOMP_XESS_ENABLED
void CheckSdkContext() {
  using namespace mcla::gpu::latency;
  struct Api {
    mutable std::vector<xell_sleep_params_t> requests;
    mutable int contexts[2]{};
    bool refuse = false;
    xell_result_t create_result = XELL_RESULT_SUCCESS;
    xell_result_t mode_result = XELL_RESULT_SUCCESS;
    xell_result_t xellD3D12CreateContext(ID3D12Device*, xell_context_handle_t* handle) const {
      *handle = reinterpret_cast<xell_context_handle_t>(&contexts[!requests.empty()]);
      return create_result;
    }
    xell_result_t xellSetSleepMode(xell_context_handle_t, const xell_sleep_params_t* params) const {
      requests.push_back(*params);
      return refuse ? XELL_RESULT_ERROR_UNSUPPORTED_DRIVER : mode_result;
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
  constexpr xell_result_t failures[] = {
      XELL_RESULT_ERROR_UNSUPPORTED_DEVICE, XELL_RESULT_ERROR_UNSUPPORTED_DRIVER,
      XELL_RESULT_ERROR_UNINITIALIZED, XELL_RESULT_ERROR_INVALID_ARGUMENT, XELL_RESULT_ERROR_DEVICE,
      XELL_RESULT_ERROR_NOT_IMPLEMENTED, XELL_RESULT_ERROR_INVALID_CONTEXT,
      XELL_RESULT_ERROR_UNSUPPORTED, XELL_RESULT_ERROR_UNKNOWN};
  for (const auto result : failures) for (const bool mode_failure : {false, true}) {
    Api fake;
    if (mode_failure) fake.mode_result = result; else fake.create_result = result;
    const auto start = StartXellContext(fake, nullptr);
    const auto reason = XellStartFailureReason(start.result);
    const auto expected = result == XELL_RESULT_ERROR_UNSUPPORTED_DEVICE ? XellReason::kDevice :
                          result == XELL_RESULT_ERROR_UNSUPPORTED_DRIVER ? XellReason::kDriver : XellReason::kFailed;
    Check(start.result == result && start.mode_failed == mode_failure && reason == expected &&
          XellFgProbeAccepted(false, reason) == (expected == XellReason::kFailed) &&
          XellProbeResult(XellReason::kUnknown, false, false, reason) == expected,
          "create and mode failures classify the SDK result consistently");
  }
  Check(XellStartFailureReason(XELL_RESULT_SUCCESS) == XellReason::kFailed,
        "a success with no context remains a retryable failure");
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

int main(int argc, char** argv) {
  CheckXellFacts();
  CheckFrameGenerationHandover();
  CheckFrameGenerationDecision();
  CheckInitialFrameHandover();
  CheckFrameGenerationPacing();
  CheckModes();
  CheckRestoreGate();
  CheckProxyFallbackSequence();
  CheckUnavailableFallback();
  CheckHandover();
  CheckFrameOwners();
  CheckExplicitOwnerTransitions();
  CheckPacingWiring(argc > 1 ? std::filesystem::path(argv[1])
                            : std::filesystem::path(__FILE__).parent_path().parent_path());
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
