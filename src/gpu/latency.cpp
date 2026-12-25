// MCLA GPU renderer -- the GPU vendor's latency reducer: the policy, the frame
// bookkeeping and the calls the game and the renderer make. See latency.h for
// what it is, where each marker goes and why the game's limiter keeps the cap; the
// driver halves are latency_d3d12.cpp and latency_vulkan.cpp.
//
// Design followed (not copied): the MCLA fork's rexglue-low-latency.patch
// (include/rex/ui/low_latency.h, src/ui/low_latency.cpp), written by the same
// author; its Xenia presenters become Plume's device and swap chain here, and
// frame generation, which has no counterpart in this renderer, is left out.

#include "latency.h"
#include "settings/immortal.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "settings/larecomp_settings.h"
#include <rex/logging/log_category.h>

#include "backend.h"
#include "device.h"
#include "display_refresh.h"
#include "gpu.h"
#include "latency_backend.h"
#include "mc_engine/cinematic/capture_mode.h"
#include "mc_engine/hooks/frame_limit.h"
#include "stream.h"
#include "swap_chain.h"

namespace mcla::gpu::latency {

namespace {

using Clock = std::chrono::steady_clock;

uint64_t NowUs() {
  return uint64_t(
      std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch())
          .count());
}

// --- the frame bookkeeping -------------------------------------------------------------
// Frames the pairing remembers (a power of two does not matter here: the index is id % kRing).
constexpr uint64_t kRing = 16;
// Started frames still waiting for their swap beyond which the oldest are written off. Below
// kRing, so that a waiting frame's slot has not been reused.
constexpr uint64_t kMaxWaiting = 8;
// A started frame with a newer one behind it that has waited this long for its swap was lost
// (an update the game merged into the next one, or a swap that never came).
constexpr uint64_t kLostAfterUs = 250'000;

// --- the policy ------------------------------------------------------------------------
// The first passes after the driver takes the mode make no wait: it has seen no markers of
// the frames before them (none go out while the reducer is off).
constexpr uint32_t kWarmupPasses = 2;
// A driver mode that is refused is asked again a second later, twice more, before it counts as
// not working.
constexpr uint32_t kMaxRefusals = 3;
constexpr uint64_t kRetryUs = 1'000'000;
// A mode the reducer could not even ask for because its API was held for seconds by something else
// (Streamline making a DLSS feature) is no refusal: asked again this soon, as often as it takes.
constexpr uint64_t kBusyRetryUs = 100'000;
// A wait before the frame over this is long. Three long waits among the last eight give the
// reducer up for a while: the driver is told to leave the mode. It is tried
// again after 5 s, then 10, 20, 40 and at most 60 s while it keeps failing; 30 s without a long
// wait starts the pause at 5 s again.
constexpr uint64_t kLongWaitUs = 250'000;
constexpr uint32_t kLongWaitsToGiveUp = 3;
constexpr uint64_t kFirstBackoffUs = 5'000'000;
constexpr uint64_t kMaxBackoffUs = 60'000'000;
constexpr uint64_t kHealthyUs = 30'000'000;
// After DLSS frame generation (RearmDriver) the device's own reducer stays in the neutral mode for at
// least this many frames and this long, calling the driver's wait all the while, before it is turned on
// again.
constexpr uint32_t kRearmPasses = 8;
constexpr uint64_t kRearmMinUs = 250'000;

// What mcla_gpu_low_latency asks for, for this reducer.
// DLSS frame generation runs and the reducer is Streamline's (UseStreamline).
std::atomic<bool> g_streamline_on{false};

Want ReadWant(const Reducer& reducer) {
  return ModeWanted(larecomp::settings::mcla_gpu_low_latency.Get(), reducer.OnByDefault(),
                    reducer.SupportsBoost(),
                    FrameGenerationRunning() || g_streamline_on.load(std::memory_order_relaxed));
}

// The update thread's own state.
struct UpdateState {
  uint64_t started = 0;  // frames numbered so far (published below)
  // The mode the driver has.
  bool applied_on = false;
  bool applied_boost = false;
  uint32_t warmup_passes = 0;
  uint32_t refusals = 0;
  uint64_t retry_at_us = 0;
  bool failed = false;  // refused kMaxRefusals times: off until the next start
  bool busy_logged = false;  // the first mode that had to wait for the vendor's API was said
  // The watchdog.
  uint8_t long_history = 0;  // bit 0 is the latest wait
  uint64_t paused_until_us = 0;
  uint64_t backoff_us = kFirstBackoffUs;
  uint64_t on_since_us = 0;
  bool sleep_failure_logged = false;
  // RearmDriver: frames and time left in the neutral mode, and whether the reducer was told it.
  uint32_t neutral_passes = 0;
  uint64_t neutral_until_us = 0;
  bool neutral_told = false;
};

struct Module {
  // The reducer: set by Initialize, taken by Shutdown.
  std::mutex mutex;
  std::shared_ptr<Reducer> reducer;
  // A retained exit can overlap a latency wait or a vendor call. Keep their
  // reducers alive without publishing them or calling into the driver.
  std::shared_ptr<Reducer> retained_reducer;
  std::shared_ptr<Reducer> retained_base;

  std::atomic<bool> xell_active{false};
  std::atomic<XellReason> xell_reason{XellReason::kUnknown};
  std::atomic<XellReason> xell_probe_reason{XellReason::kUnknown};
  XellFgProbeState xell_fg_probe;
  std::atomic<PresentTopology> xell_topology{PresentTopology::kUnknown};
  std::atomic<bool> xell_proxy{false};
  XellPacingState xell_state;
  XellFgHandover xell_fg_handover;
  std::atomic<bool> xell_handover_paced{false};
  std::mutex xell_mutex;
  bool xell_standalone = false;
  bool xell_debug = false;
  bool xell_test_wrap_started = false;
  bool xell_test_wrap_pending = false;
  bool xell_recovery_pending = false;
  XellPacing xell_pacing;
  std::shared_ptr<XellReducer> xell;
  FrameIds xell_ids;
  FrameId handover;

  // The pause menu, from any thread.
  std::atomic<Kind> kind{Kind::kNone};
  std::atomic<bool> auto_on{false};
  std::atomic<Health> health{Health::kOk};

  // True while there is a reducer: frames are numbered and paired whether it is on or not, so
  // turning it on in the middle of a session finds the swaps and the passes in step.
  std::atomic<bool> counting{false};
  // Frames started by the update thread; the slot of frame n is n % kRing, written before the
  // count is.
  std::atomic<uint64_t> published{0};
  std::atomic<uint64_t> ring_start_us[kRing] = {};
  std::atomic<bool> ring_marked[kRing] = {};  // the reducer was on when it started
  // How many of the started frames the guest swap thread / the host render thread have paired
  // with a swap.
  std::atomic<uint64_t> guest_cursor{0};
  std::atomic<uint64_t> host_cursor{0};

  // The device's own reducer, kept while Streamline's is the one in use (UseStreamline); `epoch`
  // counts the changes of `reducer`, which the update thread sees to forget what it applied to the
  // old one. `mode_applied` and `sleeps` mirror the update thread's state for the other threads.
  std::shared_ptr<Reducer> base;
  std::atomic<uint32_t> epoch{0};
  std::atomic<bool> mode_applied{false};
  std::atomic<uint32_t> sleeps{0};
  // RearmDriver's request, taken by the update thread at its next frame start; and the driver's waits
  // it has made since TakeSleepStats (the number of calls and the microseconds they took).
  std::atomic<bool> rearm_request{false};
  std::atomic<uint64_t> sleep_calls{0};
  std::atomic<uint64_t> sleep_us{0};

  UpdateState update;  // the update thread
  bool xell_fg_disable_reported = false;  // the update thread
  uint32_t update_epoch = 0;
  // The host render thread: the marked frame it is recording (0: none), and whether the present
  // in progress is an idle one.
  uint64_t render_id = 0;
  bool idle_present = false;

  std::shared_ptr<Reducer> Get() {
    std::lock_guard lock(mutex);
    return reducer;
  }
};

Module& M() {
  static Module& module = larecomp::Leak<Module>();
  return module;
}

void MarkOtherReducer(const std::shared_ptr<Reducer>& reducer, Marker marker, uint64_t frame) {
  M().xell_fg_handover.Marker([&] { reducer->SetMarker(marker, frame); });
}

thread_local FrameId xell_update;
thread_local bool xell_update_paced = false;

bool SendXell(FrameId id, FramePhase phase, bool allow_pacing = true) {
  auto& m = M();
  return id && m.xell_ids.Advance(id, m.epoch.load(std::memory_order_acquire), phase, [&] {
    const auto reducer = RetainXell();
    if (!reducer) return false;
    if (!m.xell_state.Emit(id, phase, allow_pacing, xell_update_paced,
                           [&] { return reducer->Emit(id, phase); })) return false;
    if (!m.xell_debug) return true;
    constexpr std::array names{"sleep", "simulation-start", "input-sample", "simulation-end",
                               "render-submit-start", "render-submit-end", "present-start", "present-end"};
    REXLOG_INFO("[gpu] XeLL frame: game={} id={} xell={} epoch={} phase={}", id.game_frame,
                id.value, XellFrameId(id), id.epoch, names[static_cast<std::size_t>(phase)]);
    return true;
  });
}

// The next started frame the consumer behind `cursor` has not paired yet, or 0 when every started
// frame is paired (a swap the update thread did not start a frame for). `marked`: the reducer was
// on when that frame started.
uint64_t Pair(Module& m, std::atomic<uint64_t>& cursor, bool* marked) {
  const uint64_t published = m.published.load(std::memory_order_acquire);
  uint64_t done = cursor.load(std::memory_order_relaxed);
  if (done >= published) {
    return 0;
  }
  if (published - done > kMaxWaiting) {
    done = published - 1;  // the swaps fell far behind: all but the newest frame were lost
  } else if (done + 1 < published) {
    const uint64_t now = NowUs();
    while (done + 1 < published) {
      const uint64_t start = m.ring_start_us[(done + 1) % kRing].load(std::memory_order_relaxed);
      if (now <= start || now - start <= kLostAfterUs) {
        break;
      }
      ++done;
    }
  }
  const uint64_t id = done + 1;
  cursor.store(id, std::memory_order_relaxed);
  *marked = m.ring_marked[id % kRing].load(std::memory_order_relaxed);
  return id;
}

// Tells the driver the mode `on` / `boost`, and keeps what it answered.
void ApplyMode(UpdateState& u, Reducer& reducer, bool on, bool boost, uint64_t now) {
  if (reducer.SetMode(on, boost)) {
    const bool was_on = u.applied_on;
    u.applied_on = on;
    u.applied_boost = on && boost;
    M().mode_applied.store(on, std::memory_order_relaxed);
    u.refusals = 0;
    if (on && !was_on) {
      u.warmup_passes = kWarmupPasses;
      u.on_since_us = now;
      u.long_history = 0;
      REXLOG_INFO("[gpu] low latency: {} on{}", reducer.Name(), boost ? " with boost" : "");
    } else if (!on && was_on) {
      REXLOG_INFO("[gpu] low latency: {} off", reducer.Name());
    }
    return;
  }
  if (reducer.Busy()) {
    // Not a refusal: the call did not get to the vendor (Streamline's lock is held for a DLSS
    // feature's creation, 8 s on an RTX 5080). The mode is asked for again soon, with nothing counted
    // against the reducer; until it is taken the frames carry no markers.
    u.retry_at_us = now + kBusyRetryUs;
    if (!u.busy_logged) {
      u.busy_logged = true;
      REXLOG_INFO("[gpu] low latency: {} is busy with something that takes seconds (a DLSS feature "
                  "being made); its mode is taken as soon as it is free",
                  reducer.Name());
    }
    return;
  }
  if (!on) {
    // The driver would not leave the mode; nothing more can be done about it.
    M().xell_fg_handover.Block();
    u.applied_on = false;
    u.applied_boost = false;
    return;
  }
  if (++u.refusals >= kMaxRefusals) {
    u.failed = true;
    REXLOG_WARN("[gpu] low latency: the driver refused {}'s mode {} times; it stays off until the "
                "game is started again",
                reducer.Name(), kMaxRefusals);
    if (!reducer.SetMode(false, false)) M().xell_fg_handover.Block();
    u.applied_on = false;
    u.applied_boost = false;
    return;
  }
  u.retry_at_us = now + kRetryUs;
}

// One wait of the driver's, timed by the caller. Gives the reducer up for a while when too many
// are long.
void WatchWait(UpdateState& u, Reducer& reducer, uint64_t waited_us, uint64_t now) {
  const uint64_t limit = kLongWaitUs;
  const bool is_long = waited_us > limit;
  u.long_history = uint8_t((u.long_history << 1) | (is_long ? 1u : 0u));
  if (std::popcount(u.long_history) >= int(kLongWaitsToGiveUp)) {
    u.paused_until_us = now + u.backoff_us;
    REXLOG_WARN("[gpu] low latency: {} kept the game waiting too long ({} of the last 8 frames "
                "waited over {} ms, the last {} ms); off for {} s",
                reducer.Name(), std::popcount(u.long_history), limit / 1000, waited_us / 1000,
                u.backoff_us / 1'000'000);
    u.backoff_us = std::min(u.backoff_us * 2, kMaxBackoffUs);
    u.long_history = 0;
    if (!reducer.SetMode(false, false)) M().xell_fg_handover.Block();
    u.applied_on = false;
    u.applied_boost = false;
  } else if (!is_long && u.on_since_us && now - u.on_since_us > kHealthyUs) {
    u.backoff_us = kFirstBackoffUs;
  }
}

}  // namespace

// ---------------------------------------------------------------------------------------
// The pause menu
// ---------------------------------------------------------------------------------------

Kind AvailableKind() {
  return M().kind.load(std::memory_order_relaxed);
}

bool AutoIsOn() {
  return M().auto_on.load(std::memory_order_relaxed);
}

Health CurrentHealth() {
  return M().health.load(std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------------------
// The guest's threads
// ---------------------------------------------------------------------------------------

void OnFrameStart() {
  Module& m = M();
  if (!m.xell_fg_handover.CanUpdate(m.counting.load(std::memory_order_acquire))) {
    return;
  }
  const std::shared_ptr<Reducer> reducer = m.Get();
  if (!reducer) {
    return;
  }
  UpdateState& u = m.update;
  if (const uint32_t epoch = m.epoch.load(std::memory_order_acquire); epoch != m.update_epoch) {
    // The reducer changed (UseStreamline): what the old one was told and what it refused do not
    // carry over; the new one takes the mode at once and makes no wait for the first passes.
    m.update_epoch = epoch;
    u.applied_on = false;
    u.applied_boost = false;
    u.warmup_passes = 0;
    u.refusals = 0;
    u.retry_at_us = 0;
    u.failed = false;
    u.busy_logged = false;
    u.long_history = 0;
    u.paused_until_us = 0;
    u.backoff_us = kFirstBackoffUs;
    u.sleep_failure_logged = false;
    u.neutral_passes = 0;  // (RearmDriver's request is taken below, after this)
    u.neutral_until_us = 0;
    u.neutral_told = false;
    m.mode_applied.store(false, std::memory_order_relaxed);
    m.sleeps.store(0, std::memory_order_relaxed);
  }
  m.xell_fg_handover.Frame(NowUs(), u.retry_at_us, kBusyRetryUs,
      [&] { return reducer->DisableForXell(); }, [&] { return reducer->Busy(); },
      [&](bool busy) {
          if (!m.xell_fg_disable_reported) {
            REXLOG_WARN("[gpu] XeLL: {} could not leave its latency mode{}", reducer->Name(),
                        busy ? "; trying again" : "; frame generation is unavailable");
            m.xell_fg_disable_reported = true;
          }
      }, [&] {
        u.applied_on = u.applied_boost = false;
        m.mode_applied.store(false, std::memory_order_release);
        m.xell_fg_disable_reported = false;
        REXLOG_INFO("[gpu] XeLL: {} is off for frame generation", reducer->Name());
      }, [&] {
    const uint64_t id = ++u.started;
    m.ring_start_us[id % kRing].store(NowUs(), std::memory_order_relaxed);
    m.ring_marked[id % kRing].store(false, std::memory_order_relaxed);
    m.published.store(id, std::memory_order_release);
  }, [&] {
  // RearmDriver: the device's own reducer (not Streamline's) goes through the neutral mode first.
  if (m.rearm_request.load(std::memory_order_relaxed) &&
      !g_streamline_on.load(std::memory_order_relaxed) &&
      m.rearm_request.exchange(false, std::memory_order_acq_rel) && reducer->SupportsRearm()) {
    u.neutral_passes = kRearmPasses;
    u.neutral_until_us = NowUs() + kRearmMinUs;
    u.neutral_told = false;
    REXLOG_INFO("[gpu] low latency: {} stays in its neutral mode for {} frames and {} ms, the driver's "
                "wait still called, before it is turned on again (DLSS frame generation ended)",
                reducer->Name(), kRearmPasses, kRearmMinUs / 1000);
  }
  const uint64_t id = u.started + 1;
  uint64_t now = NowUs();

  // The mode: what the setting asks for, less what the watchdog and the driver's refusals say.
  const Want want = ReadWant(*reducer);
  const bool paused = now < u.paused_until_us;
  const bool neutral = u.neutral_passes > 0 || now < u.neutral_until_us;
  const bool on = want.on && !u.failed && !paused && !neutral;
  const bool boost = on && want.boost;
  if (neutral && !u.neutral_told) {
    // This reducer is the last to write the driver's sleep mode, and writes the neutral one (what
    // Streamline's Reflex left in it is the mode off already, but not from this reducer's call).
    u.neutral_told = true;
    if (!reducer->SetMode(false, false)) m.xell_fg_handover.Block();
  }
  if (on != u.applied_on || (on && boost != u.applied_boost)) {
    if (now >= u.retry_at_us) {
      ApplyMode(u, *reducer, on, boost, now);
    }
  }
  m.health.store(u.failed ? Health::kFailed : (paused ? Health::kPaused : Health::kOk),
                 std::memory_order_relaxed);

  // The driver's wait, before the game reads its input (none in the warm-up passes).
  if (neutral && !u.applied_on) {
    // Reflex's own checklist: the wait is called whatever the mode, so the driver sees the game's
    // frames the way it does with Reflex off (the call returns at once).
    const uint64_t before = NowUs();
    const bool slept = reducer->Sleep(id);
    now = NowUs();
    if (slept) {
      m.sleep_calls.fetch_add(1, std::memory_order_relaxed);
      m.sleep_us.fetch_add(now - before, std::memory_order_relaxed);
    }
  } else if (u.applied_on) {
    if (u.warmup_passes > 0) {
      --u.warmup_passes;
    } else {
      const uint64_t before = NowUs();
      const bool slept = reducer->Sleep(id);
      now = NowUs();
      if (slept) {
        m.sleeps.fetch_add(1, std::memory_order_relaxed);
        m.sleep_calls.fetch_add(1, std::memory_order_relaxed);
        m.sleep_us.fetch_add(now - before, std::memory_order_relaxed);
      }
      if (!slept && !u.sleep_failure_logged) {
        u.sleep_failure_logged = true;
        REXLOG_WARN("[gpu] low latency: {}'s wait before the frame did not run (no swap chain "
                    "yet, or the driver refused the call)",
                    reducer->Name());
      }
      WatchWait(u, *reducer, now - before, now);
    }
  }
  if (neutral && u.neutral_passes > 0) {
    --u.neutral_passes;
  }

  // The frame starts now: published for the swaps (guest side and host side) to pair with, then
  // marked. The slot is written before the count that makes it visible.
  now = NowUs();
  const bool marked = u.applied_on;
  m.ring_start_us[id % kRing].store(now, std::memory_order_relaxed);
  m.ring_marked[id % kRing].store(marked, std::memory_order_relaxed);
  u.started = id;
  m.published.store(id, std::memory_order_release);
  if (marked) {
    // The input sample is taken at the frame's start too: the game reads its pad in the update
    // that follows the engine timer, and nothing in a frame comes before the timer.
    MarkOtherReducer(reducer, Marker::kSimulationStart, id);
    MarkOtherReducer(reducer, Marker::kInputSample, id);
  }
  });
}

void OnGuestSwap() {
  Module& m = M();
  if (!m.counting.load(std::memory_order_acquire)) {
    return;
  }
  bool marked = false;
  const uint64_t id = Pair(m, m.guest_cursor, &marked);
  if (!id || !marked) {
    return;
  }
  if (const std::shared_ptr<Reducer> reducer = m.Get()) {
    MarkOtherReducer(reducer, Marker::kSimulationEnd, id);
  }
}

std::shared_ptr<XellReducer> RetainXell() {
  auto& m = M();
  if (!m.xell_active.load(std::memory_order_acquire)) return {};
  std::lock_guard lock(m.xell_mutex);
  return m.xell_active.load(std::memory_order_relaxed) ? m.xell : nullptr;
}

bool XellOwnsPacing() { return M().xell_state.OwnsPacing(); }
void PublishXellProbe(XellReason reason) {
  auto& m = M();
  m.xell_reason.store(reason, std::memory_order_release);
  auto previous = m.xell_probe_reason.load(std::memory_order_relaxed);
  while (reason != XellReason::kUnknown &&
         (previous == XellReason::kUnknown || (previous == XellReason::kFailed && reason == XellReason::kReady)) &&
         !m.xell_probe_reason.compare_exchange_weak(previous, reason, std::memory_order_release,
                                                   std::memory_order_relaxed)) {}
}
void PublishXellFgProbe(bool files_available) { M().xell_fg_probe.Publish(files_available); }
XellAvailability GetXellAvailability() {
#if !defined(_WIN32)
  return {XellReason::kWindows, false, false, false, {}, false, XellReason::kWindows};
#else
  if (ActiveBackend() != Backend::kD3D12)
    return {XellReason::kD3d12, false, false, false, {}, false, XellReason::kD3d12};
  auto& m = M();
  const auto topology = m.xell_topology.load(std::memory_order_acquire);
  const auto fg_probe = m.xell_fg_probe.Read();
  bool context_present;
  {
    std::lock_guard lock(m.xell_mutex);
    context_present = bool(m.xell);
  }
  const auto reason = ResolveXellReason(m.xell_reason.load(std::memory_order_acquire),
      topology != PresentTopology::kUnknown, topology == PresentTopology::kSameAdapter,
      m.xell_state.Failed() || !context_present || m.xell_pacing.Stopped());
  return {reason, m.xell_proxy.load(std::memory_order_acquire), m.xell_state.Enabled(),
          XellFgUsable(context_present, m.xell_pacing.Stopped(), m.xell_state.Failed()),
          topology == PresentTopology::kUnknown ? std::nullopt :
              std::optional{topology == PresentTopology::kSameAdapter},
          fg_probe,
          m.xell_probe_reason.load(std::memory_order_acquire)};
#endif
}
void RequestXellFgHandover(bool wanted) {
  auto& m = M();
  const bool counting = m.counting.load(std::memory_order_acquire);
  RequestFgHandover(m.xell_fg_handover, m.xell_pacing, wanted, counting,
                    m.xell_state.BlocksSchedule(), bool(m.xell));
}
bool XellFgHandoverReady() { return M().xell_fg_handover.Ready(); }
bool XellPacingUnavailable() {
  auto& m = M();
  return !m.xell || m.xell_state.Failed() || m.xell_pacing.NeedsRecovery();
}
bool XellEnabled() { return M().xell_state.Enabled(); }
bool XellBlocksSchedule() { return M().xell_state.BlocksSchedule(); }
bool XellProxyInUse() { return M().xell_proxy.load(std::memory_order_acquire); }
bool XellProxyTeardownReady() {
  auto& m = M();
  return XellProxyTeardownReady(m.xell_pacing.Stopped(), m.xell_state.BlocksSchedule(),
                               m.xell_ids.Quiesced());
}
bool XellProxyCallsRetired() {
  auto& m = M();
  return XellProxyTeardownReady(m.xell_pacing.Stopped(), false, m.xell_ids.Quiesced());
}
bool XellPacedUpdate() { return xell_update_paced; }
bool XellPacedHandOver() { return M().xell_handover_paced.load(std::memory_order_acquire); }

void XellFrameStart(bool allow_pacing) {
  auto& m = M();
  xell_update_paced = false;
  if (!m.xell_active.load(std::memory_order_acquire)) return;
  DiscardXell(std::exchange(xell_update, {}));
  const FrameId id = m.xell_ids.Start(m.epoch.load(std::memory_order_acquire),
                                      mc::cinematic::UpdateCount());
  if (SendXell(id, FramePhase::kSleep, allow_pacing) && SendXell(id, FramePhase::kSimulationStart) &&
      SendXell(id, FramePhase::kInputSample)) {
    xell_update = id;
  } else {
    DiscardXell(id);
  }
}

void XellHandOver() {
  auto& m = M();
  m.xell_handover_paced.store(std::exchange(xell_update_paced, false), std::memory_order_release);
  if (!m.xell_active.load(std::memory_order_acquire)) return;
  auto id = std::exchange(xell_update, {});
  if (!SendXell(id, FramePhase::kSimulationEnd)) DiscardXell(std::exchange(id, {}));
  std::lock_guard lock(m.xell_mutex);
  DiscardXell(m.handover);
  m.handover = m.xell_active.load(std::memory_order_relaxed) ? id : FrameId{};
}

FrameId TakeXellHandOver(bool& paced) {
  auto& m = M();
  paced = m.xell_handover_paced.exchange(false, std::memory_order_acq_rel);
  if (!m.xell_active.load(std::memory_order_acquire)) return {};
  std::lock_guard lock(m.xell_mutex);
  return std::exchange(m.handover, {});
}

FrameId XellPresentRecord(const CommandStream& stream) {
  auto& m = M();
  if (m.idle_present || !m.xell_active.load(std::memory_order_acquire)) return {};
  auto position = stream.consumer_position();
  const auto* record = stream.Peek(&position);
  return record && record->type == RecordType::kPresent
      ? reinterpret_cast<const PresentRecord*>(record + 1)->xell_frame : FrameId{};
}

void MarkXell(FrameId id, FramePhase phase) { SendXell(id, phase); }
void DiscardXell(FrameId id) {
  if (id) M().xell_ids.Discard(id);
}

static void PauseXellFrames(Module& m) {
  m.xell_active.store(false, std::memory_order_release);
  m.xell_state.SetEnabled(false);
  m.xell_ids.Detach();
  m.handover = {};
}

#if defined(LARECOMP_GPU_HAS_D3D12)
std::shared_ptr<XellReducer> XellForProxy(Device& device, SwapChain& chain) {
  auto& m = M();
  std::lock_guard lock(m.xell_mutex);
  if (m.xell_pacing.Stopped()) return {};
  if (!EnsureProxyXell(m.xell, m.xell_active.load(std::memory_order_relaxed),
                       [&] { return CreateXellReducer(device, chain, /*pass_through=*/true); },
                       [&] { return m.xell_ids.Attach(); }, [&] {
                         m.xell_state.ResetFailure();
                         m.xell_active.store(true, std::memory_order_release);
                       })) return {};
  if (m.xell_debug && larecomp::settings::mcla_test_xell_wrap.Get() && !m.xell_test_wrap_started) {
    m.xell_test_wrap_pending = true;
    m.xell_test_wrap_started = true;
  }
  return m.xell;
}
#endif

void StopXellFrames() {
  auto& m = M();
  std::lock_guard lock(m.xell_mutex);
  m.xell_pacing.Stop();
  m.xell_fg_handover.Stop();
  m.xell_state.Stop();
  PauseXellFrames(m);
  if (const auto failures = m.xell_state.TakeMarkerFailures()) {
    REXLOG_WARN("[gpu] XeLL: {} marker call(s) failed", failures);
  }
}

bool PollXellPacing(Device& device, SwapChain& chain,
                    bool generated, bool xess_requested, bool vsync,
                    const std::function<bool()>& suspend_xess,
                    const std::function<void()>& retire_deadline,
                    const std::function<bool()>& prepare_proxy_rebuild) {
#if defined(LARECOMP_GPU_HAS_D3D12)
  auto& m = M();
  m.xell_topology.store(chain.present_topology(), std::memory_order_release);
  m.xell_proxy.store(chain.using_xess_proxy(), std::memory_order_release);
  if (m.xell_pacing.NeedsRecovery() && chain.using_xess_proxy()) return true;
  // A permanently stuck XeLL call or GPU wait cannot be retired safely.
  if (m.xell_pacing.NeedsRecovery() && !chain.using_xess_proxy() && m.xell_ids.Quiesced() &&
      prepare_proxy_rebuild()) {
    std::shared_ptr<XellReducer> retiring;
    bool retired = false;
    {
      std::lock_guard lock(m.xell_mutex);
      retired = RetireUnavailableXell(m.xell_pacing, m.xell_state, m.xell_ids.Quiesced(),
                                      m.xell, false, true, retiring);
      if (retired) {
        m.xell_standalone = false;
        m.xell_recovery_pending = false;
      }
    }
    if (retired) {
      retiring.reset();
      RequestFgHandover(m.xell_fg_handover, m.xell_pacing, false,
                        m.counting.load(std::memory_order_acquire), false, false);
      REXLOG_INFO("[gpu] ordinary pacing restored after retiring the failed XeLL context");
    }
  }
  if (m.xell_pacing.Stopped()) return chain.using_xess_proxy();
  if (!m.xell) RecoverXellAfterProxy(m.xell_recovery_pending, chain.using_xess_proxy(), [&] {
    const auto fg_capability = GetXessFrameGenerationAvailability();
    auto next = CreateXellReducer(device, chain, XellNeedsPassThrough(m.xell_debug, fg_capability));
    std::lock_guard lock(m.xell_mutex);
    if (next && !m.xell_pacing.Stopped() && m.xell_ids.Attach()) {
      m.xell = std::move(next);
      m.xell_pacing.Restart();
      m.xell_state.ResetFailure();
      m.xell_active.store(true, std::memory_order_release);
      return true;
    }
    return false;
  });
  if (!m.xell) return false;
  const bool eligible = StandaloneXellEligible(m.xell_standalone, !chain.empty(), chain.present_topology(),
                                              chain.through_wrapper(), m.xell_state.Failed());
  auto want = StandaloneXellMode(eligible,
      ModeWanted(larecomp::settings::mcla_gpu_low_latency.Get(), true, false, false).on,
      mc::cinematic::FixedStepActive(), generated,
      mc::pacing::VendorFrameLimit(mc::pacing::ReplayStep(), mc::pacing::FpsLimit()),
      larecomp::settings::xell_owns_pacing.Get());
  if (chain.using_xess_proxy()) {
    static Clock::time_point refresh_at{};
    static uint32_t refresh_hz = 0;
    const auto now = Clock::now();
    if (now >= refresh_at) {
      refresh_hz = ReadDisplayRefreshHz(chain.window());
      refresh_at = now + std::chrono::seconds(1);
    }
    const int32_t cap = mc::pacing::VendorFrameLimit(
        mc::pacing::ReplayStep(), XellFgCap(larecomp::settings::mcla_gpu_frame_generation_fps_limit.Get(),
                                            mc::pacing::FpsLimit(), refresh_hz, chain.XessConfiguredMultiplier()));
    want = XellFgMode(xess_requested, m.xell_fg_handover.HoldForXell(),
                      mc::cinematic::FixedStepActive(), m.xell_state.Failed(), cap);
  }
  if (want.enabled) want.output_revision = (chain.display_revision() << 1) | uint64_t(vsync);
  const bool wrap = m.xell_active.load(std::memory_order_acquire) &&
                    (m.xell_ids.ReadyToReset() || (m.xell_test_wrap_pending && chain.using_xess_proxy()));
  bool installed = false;
  using Drain = XellPacing::Drain;
  const auto result = m.xell_pacing.Update(want, wrap, XellPacing::Clock::now(), [&] {
    // A deferred present may still carry a tagged frame. Consume it before
    // disabling generation so it cannot turn generation back on mid-drain.
    if (chain.using_xess_proxy()) retire_deadline();
    const bool suspended = !chain.using_xess_proxy() || suspend_xess();
    {
      std::lock_guard lock(m.xell_mutex);
      BeginXellDrain(m.xell_pacing, m.xell_state, suspended, [&] { PauseXellFrames(m); });
    }
  }, retire_deadline, [&](XellPacing::Clock::time_point deadline) {
    if (device.CheckLost("XeLL drain")) return Drain::kFailed;
    if (!m.xell_ids.Quiesced()) return Drain::kPending;
    const bool idle = m.xell->DrainGpu(device.queue(), deadline);
    const bool lost = device.CheckLost("after XeLL drain");
    return idle && !lost ? Drain::kReady : Drain::kFailed;
  }, [&](XellMode mode, bool replace) {
    if (m.xell_pacing.Stopped()) return false;
    if (replace) {
      installed = ReplaceXellForChain(chain, [&] {
        bool rebound = false;
        chain.RecreateXessProxy([&]() -> std::shared_ptr<XellReducer> {
          std::lock_guard lock(m.xell_mutex);
          if (m.xell_pacing.Stopped()) return {};
          rebound = ReplaceUnsharedXell(m.xell, [&] {
            REXLOG_INFO("[gpu] XeLL: retired the drained context before replacement");
            return CreateXellReducer(device, chain, /*pass_through=*/true);
          });
          if (!rebound && !m.xell) m.xell_recovery_pending = true;
          return rebound ? m.xell : nullptr;
        });
        if (rebound) REXLOG_INFO("[gpu] XeLL: context replaced after draining the XeSS proxy");
        return rebound;
      }, [&] {
        if (m.xell.use_count() != 1) return false;
        auto replacement = m.xell->CreateReplacement();
        if (!replacement) return false;
        std::lock_guard lock(m.xell_mutex);
        m.xell.swap(replacement);
        return true;
      }, prepare_proxy_rebuild);
      if (!installed) return false;
    }
    return !m.xell_pacing.Stopped() && ((installed && !mode.enabled) || m.xell->SetMode(mode));
  });
  using Result = XellPacing::Result;
  if (result == Result::kUnchanged || result == Result::kDraining)
    return chain.using_xess_proxy() && m.xell_pacing.NeedsRecovery();
  std::lock_guard lock(m.xell_mutex);
  if (m.xell_pacing.Stopped() && result != Result::kDrainFailed) return chain.using_xess_proxy();
  const bool owned = m.xell_pacing.OwnsPacing();
  if (result == Result::kSettled && installed) m.xell_state.ResetFailure();
  m.xell_state.SetOwner(owned);
  if (result == Result::kSettled && installed && m.xell_test_wrap_pending && chain.using_xess_proxy() &&
      m.xell_ids.TestNearWrap()) {
    m.xell_test_wrap_pending = false;
    REXLOG_INFO("[gpu] XeLL: starting frame IDs near the limit on a fresh context");
  }
  const bool active = result == Result::kSettled && m.xell_ids.Attach(installed);
  m.xell_state.SetEnabled(active && want.enabled);
  m.xell_active.store(active, std::memory_order_release);
  m.xell_state.SetDraining(false);
  if (!want.enabled || m.xell_pacing.NeedsRecovery()) {
    RequestFgHandover(m.xell_fg_handover, m.xell_pacing, false,
                      m.counting.load(std::memory_order_acquire), false, bool(m.xell));
  }
  if (owned) {
    REXLOG_INFO("[gpu] XeLL pacing active, minimum interval {} us", want.interval_us);
  } else if (result == Result::kSettled && want.enabled) {
    REXLOG_INFO("[gpu] XeLL low latency active; game controls pacing");
  } else if (result == Result::kSettled) {
    REXLOG_INFO("[gpu] ordinary pacing restored after XeLL went inactive");
  } else {
    REXLOG_WARN("[gpu] XeLL {}; retiring its context before restoring the other reducer",
                result == Result::kDrainFailed ? "could not drain before the deadline" : "refused sleep mode");
  }
  return chain.using_xess_proxy() && m.xell_pacing.NeedsRecovery();
#else
  (void)device; (void)chain; (void)generated; (void)xess_requested; (void)vsync;
  (void)suspend_xess; (void)retire_deadline; (void)prepare_proxy_rebuild;
  return false;
#endif
}

void ReleaseXell() {
  StopXellFrames();
  std::shared_ptr<XellReducer> retiring;
  std::lock_guard lock(M().xell_mutex);
  retiring.swap(M().xell);
}

// ---------------------------------------------------------------------------------------
// The renderer
// ---------------------------------------------------------------------------------------

void Initialize(Device& device, SwapChain& swap_chain) {
  Module& m = M();
  Shutdown();
  m.xell_probe_reason.store(XellReason::kUnknown, std::memory_order_release);
  m.xell_fg_probe.Reset();
  m.xell_topology.store(PresentTopology::kUnknown, std::memory_order_release);
  m.xell_fg_handover.Reset();
  std::string why;
  std::shared_ptr<Reducer> reducer;
#if defined(LARECOMP_GPU_HAS_D3D12)
  if (ActiveBackend() == ::mcla::gpu::Backend::kD3D12) {
    reducer = CreateD3D12Reducer(device.device(), why);
    m.xell_debug = larecomp::settings::debug_menu.Get() && larecomp::settings::mcla_test_xell_passthrough.Get();
    m.xell_test_wrap_started = false;
    m.xell_test_wrap_pending = false;
    m.xell_recovery_pending = false;
    const auto fg_capability = GetXessFrameGenerationAvailability();
    const bool skip_xess = larecomp::settings::debug_menu.Get() && larecomp::settings::mcla_test_skip_xess_defaults.Get();
    auto xell = skip_xess ? std::shared_ptr<XellReducer>{}
                          : CreateXellReducer(device, swap_chain, XellNeedsPassThrough(m.xell_debug, fg_capability));
    m.xell_standalone = xell && !XellAdapterRefusal(device);
    m.xell_pacing.Restart();
    m.xell_state.ResetFailure();
    m.xell_handover_paced.store(false, std::memory_order_relaxed);
    if (xell) {
      std::lock_guard lock(m.xell_mutex);
      if (xell && m.xell_ids.Attach()) {
        m.xell = std::move(xell);
        m.xell_active.store(true, std::memory_order_release);
      }
    }
  }
#endif
#if defined(LARECOMP_GPU_HAS_VULKAN)
  if (ActiveBackend() == ::mcla::gpu::Backend::kVulkan) {
    reducer = CreateVulkanReducer(device.device(), swap_chain.native(), why);
  }
#endif
  (void)swap_chain;
  if (!reducer) {
    REXLOG_INFO("[gpu] low latency: not available on {} ({}): {}; the setting is hidden and the "
                "feature stays off",
                device.backend_info(), device.description().name,
                why.empty() ? std::string("no reducer for this GPU") : why);
    return;
  }
  m.kind.store(reducer->IsReflex() ? Kind::kReflex : Kind::kAntiLag, std::memory_order_relaxed);
  m.auto_on.store(reducer->OnByDefault(), std::memory_order_relaxed);
  m.health.store(Health::kOk, std::memory_order_relaxed);
  m.update = UpdateState{};
  m.update_epoch = m.epoch.load(std::memory_order_relaxed);
  m.published.store(0, std::memory_order_relaxed);
  m.guest_cursor.store(0, std::memory_order_relaxed);
  m.host_cursor.store(0, std::memory_order_relaxed);
  m.render_id = 0;
  m.idle_present = false;
  {
    std::lock_guard lock(m.mutex);
    m.reducer = reducer;
  }
  m.counting.store(true, std::memory_order_release);
  REXLOG_INFO("[gpu] low latency: {} is available on {} ({}); mcla_gpu_low_latency = {} ({})",
              reducer->Name(), device.backend_info(), device.description().name,
              larecomp::settings::mcla_gpu_low_latency.Get(),
              ReadWant(*reducer).on ? "on" : "off");
}

bool Shutdown(ShutdownMode mode) {
  Module& m = M();
  m.xell_reason.store(XellReason::kUnknown, std::memory_order_release);
  m.xell_proxy.store(false, std::memory_order_release);
  m.counting.store(false, std::memory_order_release);
  m.xell_fg_handover.Request(false);
  std::shared_ptr<Reducer> reducer;
  std::shared_ptr<Reducer> base;
  {
    std::lock_guard lock(m.mutex);
    reducer.swap(m.reducer);
    base.swap(m.base);
    g_streamline_on.store(false, std::memory_order_relaxed);
  }
  m.kind.store(Kind::kNone, std::memory_order_relaxed);
  const bool applied = m.mode_applied.exchange(false, std::memory_order_relaxed);
  m.rearm_request.store(false, std::memory_order_relaxed);
  if (mode == ShutdownMode::kRetainedWindow) {
    // Skip SetMode(false, false). It calls the driver while a worker may
    // still be there or the device may be lost. Vulkan's latency mode belongs
    // to the swap chain and ends when the chain is destroyed.
    const bool reducer_detached = !reducer || reducer->DetachSwapChainForExit();
    const bool base_detached = !base || base->DetachSwapChainForExit();
    // These are process-lifetime owners. For example, a Vulkan sleep may
    // still use its semaphore after it released its lock on the swap chain.
    if (reducer) m.retained_reducer = std::move(reducer);
    if (base) m.retained_base = std::move(base);
    return reducer_detached && base_detached;
  }
  // XeLL calls into the driver: only on the orderly path, never on a retained exit.
  ReleaseXell();
  if (reducer) {
    if (applied && reducer->SetMode(false, false)) {
      REXLOG_INFO("[gpu] low latency: {} was set off for shutdown", reducer->Name());
    }
    reducer->Shutdown();
  }
  if (base) {
    base->Shutdown();  // the device's own, put aside while Streamline's was in use
  }
  return true;
}

void OnRenderFrameOpen() {
  Module& m = M();
  m.render_id = 0;
  if (!m.counting.load(std::memory_order_acquire) || m.idle_present) {
    return;
  }
  bool marked = false;
  const uint64_t id = Pair(m, m.host_cursor, &marked);
  if (!id || !marked) {
    return;
  }
  if (const std::shared_ptr<Reducer> reducer = m.Get()) {
    m.render_id = id;
    MarkOtherReducer(reducer, Marker::kRenderSubmitStart, id);
  }
}

void OnRenderSubmitted() {
  Module& m = M();
  if (!m.render_id) {
    return;
  }
  if (const std::shared_ptr<Reducer> reducer = m.Get()) {
    MarkOtherReducer(reducer, Marker::kRenderSubmitEnd, m.render_id);
  }
}

void OnPresentBegin() {
  Module& m = M();
  if (!m.render_id) {
    return;
  }
  if (const std::shared_ptr<Reducer> reducer = m.Get()) {
    MarkOtherReducer(reducer, Marker::kPresentStart, m.render_id);
  }
}

void OnPresentEnd() {
  Module& m = M();
  const uint64_t id = m.render_id;
  m.render_id = 0;
  if (!id) {
    return;
  }
  if (const std::shared_ptr<Reducer> reducer = m.Get()) {
    MarkOtherReducer(reducer, Marker::kPresentEnd, id);
  }
}

bool UseStreamline(bool on) {
  Module& m = M();
  std::shared_ptr<Reducer> old;
  std::shared_ptr<Reducer> next;
  {
    std::lock_guard lock(m.mutex);
    if (on == g_streamline_on.load(std::memory_order_relaxed)) {
      return true;
    }
    old = m.reducer;
  }
  m.xell_fg_handover.Invalidate();
  if (on) {
    // A switch back that was asked for and not taken yet is not for Streamline's reducer.
    m.rearm_request.store(false, std::memory_order_release);
    // (A device with no reducer of its own, `old` null, is fine: Streamline's Reflex is its own.)
    std::string why;
    next = CreateStreamlineReducer(why);
    if (!next) {
      REXLOG_WARN("[gpu] low latency: Reflex through Streamline cannot be used for frame generation: {}",
                  why);
      return false;
    }
  }
  // The old reducer is left (it was told its mode; the driver takes the mode away), the new one is
  // taken at the update thread's next frame start.
  if (old && m.mode_applied.load(std::memory_order_relaxed)) {
    if (!old->SetMode(false, false)) m.xell_fg_handover.Block();
  }
  {
    std::lock_guard lock(m.mutex);
    if (on) {
      m.base = m.reducer;
      m.reducer = next;
    } else {
      m.reducer = m.base;
      m.base.reset();
    }
    g_streamline_on.store(on, std::memory_order_relaxed);
    if (on) {
      // The frames are numbered whether a reducer is on or not (Initialize arms the counting only
      // when the device has one): with Streamline's the counting has to run too.
      m.kind.store(Kind::kReflex, std::memory_order_relaxed);
      m.auto_on.store(true, std::memory_order_relaxed);
      m.counting.store(true, std::memory_order_release);
    } else if (!m.reducer) {
      m.counting.store(false, std::memory_order_release);
      m.kind.store(Kind::kNone, std::memory_order_relaxed);
    } else {
      m.kind.store(m.reducer->IsReflex() ? Kind::kReflex : Kind::kAntiLag, std::memory_order_relaxed);
      m.auto_on.store(m.reducer->OnByDefault(), std::memory_order_relaxed);
    }
    m.xell_fg_handover.Invalidate();
    m.epoch.fetch_add(1, std::memory_order_release);
  }
  REXLOG_INFO("[gpu] low latency: the reducer is {} now",
              on ? "NVIDIA Reflex through Streamline (DLSS frame generation requires it)"
                 : "the device's own");
  return true;
}

void RearmDriver() {
  Module& m = M();
  std::shared_ptr<Reducer> own;
  {
    std::lock_guard lock(m.mutex);
    // The device's own reducer: the one put aside while Streamline's is in use, else the current one.
    own = g_streamline_on.load(std::memory_order_relaxed) ? m.base : m.reducer;
  }
  if (own && own->SupportsRearm()) {
    m.rearm_request.store(true, std::memory_order_release);
  }
}

bool ReadDriverPacing(DriverPacing* out) {
  Module& m = M();
  std::shared_ptr<Reducer> own;
  {
    std::lock_guard lock(m.mutex);
    own = g_streamline_on.load(std::memory_order_relaxed) ? m.base : m.reducer;
  }
  return own && out && own->ReadPacing(out);
}

std::string DescribePacing(const DriverPacing& p) {
  return std::format(
      "Reflex {}, the driver's wait interval {} us, the game's own wait {}, frame generation "
      "multiplier {}, driver-controlled generation {} (target {} us), fullscreen VRR {}, vsync in the "
      "control panel {}, fullscreen independent flip {}",
      p.low_latency ? "on" : "off", p.sleep_interval_us, p.game_sleep ? "seen" : "not seen",
      p.fg_multiplier, p.dynamic_control ? "yes" : "no", p.dynamic_target_us,
      p.fullscreen_vrr ? "yes" : "no", p.control_panel_vsync ? "on" : "off",
      p.fullscreen_iflip ? "yes" : "no");
}

SleepStats TakeSleepStats() {
  Module& m = M();
  SleepStats stats;
  stats.calls = m.sleep_calls.exchange(0, std::memory_order_relaxed);
  stats.total_us = m.sleep_us.exchange(0, std::memory_order_relaxed);
  return stats;
}

uint64_t RenderFrameId() {
  return M().render_id;
}

bool StreamlineRunning() {
  Module& m = M();
  return g_streamline_on.load(std::memory_order_relaxed) &&
         m.mode_applied.load(std::memory_order_relaxed) &&
         m.sleeps.load(std::memory_order_relaxed) >= 3;
}

uint64_t DetachRenderFrame() {
  Module& m = M();
  const uint64_t id = m.render_id;
  m.render_id = 0;
  return id;
}

void OnPresentBegin(uint64_t frame_id) {
  if (!frame_id) {
    return;
  }
  if (const std::shared_ptr<Reducer> reducer = M().Get()) {
    MarkOtherReducer(reducer, Marker::kPresentStart, frame_id);
  }
}

void OnPresentEnd(uint64_t frame_id) {
  if (!frame_id) {
    return;
  }
  if (const std::shared_ptr<Reducer> reducer = M().Get()) {
    MarkOtherReducer(reducer, Marker::kPresentEnd, frame_id);
  }
}

IdlePresentScope::IdlePresentScope(bool idle) : idle_(idle) {
  if (idle_) {
    M().idle_present = true;
  }
}

IdlePresentScope::~IdlePresentScope() {
  if (idle_) {
    M().idle_present = false;
  }
}

SwapChainChange::SwapChainChange() {
  Module& m = M();
  if (!m.counting.load(std::memory_order_acquire)) {
    return;
  }
  if (std::shared_ptr<Reducer> reducer = m.Get()) {
    reducer->BeginSwapChainChange();
    reducer_ = std::move(reducer);
  }
}

void SwapChainChange::Replaced(SwapChain& swap_chain) {
  if (reducer_) {
    static_cast<Reducer*>(reducer_.get())->SwapChainReplaced(swap_chain.native());
  }
}

SwapChainChange::~SwapChainChange() {
  if (reducer_) {
    static_cast<Reducer*>(reducer_.get())->EndSwapChainChange();
  }
}

SwapChainUse::SwapChainUse() {
  Module& m = M();
  if (!m.counting.load(std::memory_order_acquire)) {
    return;
  }
  if (std::shared_ptr<Reducer> reducer = m.Get()) {
    reducer->BeginSwapChainUse();
    reducer_ = std::move(reducer);
  }
}

SwapChainUse::~SwapChainUse() {
  if (reducer_) {
    static_cast<Reducer*>(reducer_.get())->EndSwapChainUse();
  }
}

}  // namespace mcla::gpu::latency
