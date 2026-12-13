#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

#include "latency_frame_ids.h"
#include "present_rules.h"

namespace mcla::gpu::latency {

struct XellMode {
  bool enabled = false;
  uint32_t interval_us = 0;
  uint64_t output_revision = 0;
  bool owns_pacing = true;

  bool operator==(const XellMode&) const = default;
};

// The render thread requests exclusive use of XeLL; the update thread confirms
// that its existing reducer really accepted the off mode. Tickets prevent a
// delayed driver call from confirming a later request.
class XellFgHandover {
 public:
  void Request(bool want) {
    auto current = request_.load();
    while (bool(current & 1) != want) {
      const auto next = ((current & ~uint64_t{1}) + 2) | uint64_t(want);
      if (request_.compare_exchange_weak(current, next)) return;
    }
  }
  bool Requested() const { return (request_.load() & 1) != 0; }
  void Invalidate() {
    auto current = request_.load();
    while (current & 1) {
      if (request_.compare_exchange_weak(current, current + 2)) return;
    }
  }
  void Block() { blocked_.store(true); Invalidate(); }
  void Stop() { stopped_.store(true); Invalidate(); }
  bool Stopped() const { return stopped_.load(); }
  bool CanUpdate(bool counting) const { return counting && !Stopped(); }
  void RequestWithCounting(bool want, bool counting) {
    Request(want);
    if (want && !counting) Quiesce([] { return true; });
  }
  void Reset() { Request(false); held_.store(false); blocked_.store(false); stopped_.store(false); }
  bool Ready() const {
    const auto ticket = request_.load();
    return (ticket & 1) && !stopped_.load() && !blocked_.load() && acknowledged_.load() == ticket &&
           request_.load() == ticket;
  }
  // The update thread holds the previous reducer off from acknowledgement
  // until the render thread has drained XeLL and explicitly releases it.
  bool HoldForXell() const { return held_.load() && Ready(); }
  bool MustKeepOff() const { return held_.load(); }
  void ReleaseAfterXellDrain() { held_.store(false); }
  template <typename Emit>
  bool Marker(Emit emit) {
    if (Stopped() || MustKeepOff() || (Requested() && !blocked_.load())) return false;
    active_.fetch_add(1);
    struct Claim { std::atomic<uint32_t>& active; ~Claim() { active.fetch_sub(1); } } claim{active_};
    if (Stopped() || MustKeepOff() || (Requested() && !blocked_.load())) return false;
    emit();
    return true;
  }
  template <typename Disable>
  bool Quiesce(Disable disable) {
    const auto ticket = request_.load();
    if (!(ticket & 1) || Stopped() || blocked_.load() || active_.load()) return false;
    if (acknowledged_.load() == ticket) {
      held_.store(true);
      return Ready();
    }
    if (!disable() || request_.load() != ticket || Stopped() || blocked_.load()) return false;
    held_.store(true);
    acknowledged_.store(ticket);
    return request_.load() == ticket && !Stopped() && !blocked_.load();
  }
  template <typename Disable, typename Busy, typename Report, typename Disabled,
            typename Held, typename Normal>
  void Frame(uint64_t now, uint64_t& retry_at, uint64_t retry_delay, Disable disable,
             Busy busy, Report report, Disabled disabled, Held held, Normal normal) {
    if (Stopped()) return;
    const bool quiesced = Requested() && Quiesce([&] {
      if (now < retry_at) return false;
      if (!disable()) {
        const bool is_busy = busy();
        if (!is_busy) Block();
        retry_at = now + retry_delay;
        report(is_busy);
        return false;
      }
      disabled();
      return true;
    });
    if (quiesced || MustKeepOff()) held();
    else normal();
  }

 private:
  std::atomic<uint64_t> request_{0};
  std::atomic<uint64_t> acknowledged_{0};
  std::atomic<uint32_t> active_{0};
  std::atomic<bool> blocked_{false};
  std::atomic<bool> stopped_{false};
  std::atomic<bool> held_{false};
};

template <typename Disable>
bool DisableAntiLagForXell(bool initialized, bool& enabled, Disable disable) {
  if (initialized && !disable()) return false;
  enabled = false;
  return true;
}

template <typename Disable>
bool DisableAntiLag(bool initialized, bool& enabled, Disable disable) {
  if (initialized) {
    enabled = false;
    (void)disable();
  }
  return true;
}

constexpr bool StandaloneXellEligible(bool standalone, bool chain_present, PresentTopology topology,
                                      bool wrapped, bool failed) {
  return standalone && chain_present && topology != PresentTopology::kCrossAdapter && !wrapped && !failed;
}

constexpr XellMode StandaloneXellMode(bool eligible, bool enabled, bool fixed_step,
                                     bool generated, int32_t fps_limit, bool xell_owns) {
  if (!eligible || !enabled || fixed_step || generated) return {};
  // Round up so that the resulting frame rate does not exceed the requested cap.
  const auto cap = fps_limit > 0 ? static_cast<uint32_t>(fps_limit) : 0;
  return {true, xell_owns && cap ? (1'000'000u + cap - 1) / cap : 0, 0, xell_owns};
}

constexpr XellMode XellFgMode(bool requested, bool acknowledged, bool fixed_step,
                             bool failed, int32_t fps_limit) {
  return StandaloneXellMode(requested && acknowledged && !failed, true, fixed_step, false, fps_limit, true);
}

constexpr int32_t XellFgCap(int32_t override_cap, int32_t player_cap, uint32_t refresh_hz, uint32_t multiplier) {
  multiplier = std::clamp(multiplier, 2u, 4u);
  const uint32_t half = refresh_hz >= 100 ? uint32_t(uint64_t(refresh_hz) * 97 / (100 * multiplier)) : 0;
  const int32_t render_cap = override_cap >= 0 ? override_cap : half ? int32_t(half) : player_cap;
  if (render_cap <= 0) return 0;
  return int32_t(std::min<uint64_t>(uint64_t(render_cap) * multiplier, 1'000'000));
}

enum class XellFenceState { kPending, kReady, kRemoved };
constexpr bool XellProxyTeardownReady(bool stopped, bool blocks_schedule, bool quiesced) {
  return !blocks_schedule && (!stopped || quiesced);
}
constexpr XellFenceState ReadXellFence(uint64_t completed) {
  if (completed == UINT64_MAX) return XellFenceState::kRemoved;
  return completed >= 1 ? XellFenceState::kReady : XellFenceState::kPending;
}

// The render thread publishes the drain and owner to the update and swap threads.
class XellPacingState {
 public:
  bool Enabled() const { return enabled_.load(std::memory_order_acquire); }
  void SetEnabled(bool enabled) { enabled_.store(enabled, std::memory_order_release); }
  bool OwnsPacing() const { return owner_.load(std::memory_order_acquire); }
  bool BlocksSchedule() const {
    return draining_.load(std::memory_order_acquire) || OwnsPacing();
  }
  bool Failed() const { return failed_.load(std::memory_order_acquire); }
  void ResetFailure() {
    std::lock_guard lock(marker_mutex_);
    last_failed_ = previous_failed_ = last_completed_ = 0;
    failed_markers_ = 0;
    failed_.store(false, std::memory_order_release);
  }
  uint64_t MarkerFailures() const { return marker_failures_.load(std::memory_order_relaxed); }
  uint64_t TakeMarkerFailures() { return marker_failures_.exchange(0, std::memory_order_relaxed); }

  void SetDraining(bool draining) { draining_.store(draining, std::memory_order_release); }
  void SetOwner(bool owner) {
    if (owner && !OwnsPacing()) {
      std::lock_guard lock(marker_mutex_);
      last_failed_ = previous_failed_ = last_completed_ = 0;
      failed_markers_ = 0;
    }
    owner_.store(owner, std::memory_order_release);
  }
  void Stop() {
    SetEnabled(false);
    SetOwner(false);
    SetDraining(false);
  }

  bool Emit(FrameId id, FramePhase phase, bool allow_pacing, bool& update_paced, const auto& emit) {
    const bool sleep = phase == FramePhase::kSleep;
    const bool pacing = OwnsPacing();
    if (sleep) {
      if (pacing && (!allow_pacing || Failed())) return false;
      // Keep this frame's owner even if mode changes before the timer or swap.
      update_paced = pacing;
    }
    const bool accepted = emit();
    if (sleep) {
      if (!accepted) {
        update_paced = false;
        marker_failures_.fetch_add(1, std::memory_order_relaxed);
        if (pacing) failed_.store(true, std::memory_order_release);
      }
      return accepted;
    }
    if (accepted && phase != FramePhase::kPresentEnd) return true;
    std::lock_guard lock(marker_mutex_);
    if (accepted && phase == FramePhase::kPresentEnd) {
      last_completed_ = std::max(last_completed_, id.value);
      if (id.value > last_failed_) failed_markers_ = 0;
    } else if (!accepted) {
      marker_failures_.fetch_add(1, std::memory_order_relaxed);
      if (id.value > last_completed_ && id.value != last_failed_ && id.value != previous_failed_) {
        previous_failed_ = id.value;
        last_failed_ = std::max(last_failed_, id.value);
        ++failed_markers_;
      }
      if (pacing && failed_markers_ >= 2) failed_.store(true, std::memory_order_release);
    }
    return accepted;
  }

 private:
  std::atomic<bool> enabled_{false};
  std::atomic<bool> owner_{false};
  std::atomic<bool> draining_{false};
  std::atomic<bool> failed_{false};
  std::atomic<uint64_t> marker_failures_{0};
  std::mutex marker_mutex_;
  uint64_t last_failed_ = 0;
  uint64_t previous_failed_ = 0;
  uint64_t last_completed_ = 0;
  uint32_t failed_markers_ = 0;
};

// After the marker gate and GPU have drained, retire the old SDK handle before
// creating the next one. A proxy retained after failed teardown keeps its lease.
template <typename Context, typename Create>
bool ReplaceUnsharedXell(std::shared_ptr<Context>& context, Create create) {
  if (context.use_count() != 1) return false;
  context.reset();
  context = create();
  return bool(context);
}

template <typename Chain, typename Rebind, typename Replace, typename Ready>
bool ReplaceXellForChain(Chain& chain, Rebind rebind, Replace replace, Ready ready) {
  if (chain.using_xess_proxy()) {
    if (!ready()) return false;
    return rebind();
  }
  return replace();
}

template <typename Context, typename Create, typename Attach, typename Activate>
bool EnsureProxyXell(std::shared_ptr<Context>& context, bool active, Create create, Attach attach, Activate activate) {
  if (context) return active;
  auto next = create();
  if (!next || !attach()) return false;
  context = std::move(next);
  activate();
  return true;
}

template <typename Create>
bool RecoverXellAfterProxy(bool& pending, bool proxy_active, Create create) {
  if (!pending || proxy_active) return false;
  pending = false;
  return create();
}

// Mode transitions run on the render thread. Stop can also be requested by shutdown.
class XellPacing {
 public:
  using Clock = std::chrono::steady_clock;
  // Use the same two-second budget as render-thread shutdown.
  static constexpr auto kDrainLimit = std::chrono::seconds(2);
  enum class Drain { kPending, kReady, kFailed };
  enum class Result { kUnchanged, kDraining, kSettled, kRefused, kDrainFailed };

  void Stop() { stopped_.store(true, std::memory_order_release); }
  bool Stopped() const { return stopped_.load(std::memory_order_acquire); }
  void Restart() {
    requested_ = applied_ = {};
    draining_ = replacing_ = refused_ = false;
    stopped_.store(false, std::memory_order_release);
  }
  bool OwnsPacing() const { return !Stopped() && applied_.enabled && applied_.owns_pacing; }
  bool Draining() const { return !Stopped() && draining_; }
  bool NeedsRecovery() const { return Stopped() || refused_; }
  // A refusal or timed-out drain leaves the SDK's actual mode unknown.
  bool SafeToRestore() const {
    return !Stopped() && !draining_ && !applied_.enabled && !replacing_ && !refused_;
  }

  // Begin closes admission. Retire also clears deadlines that raced with it.
  // DrainWork covers both in-flight SDK calls and GPU work. On a failed drain
  // retain the detached context until teardown can safely retire it.
  template <typename Begin, typename Retire, typename DrainWork, typename Apply>
  Result Update(XellMode want, bool replace, Clock::time_point now, Begin begin,
                Retire retire, DrainWork drain, Apply apply) {
    if (Stopped()) return Result::kUnchanged;
    if (want != requested_) {
      requested_ = want;
      refused_ = false;
    }
    if (refused_ || (!draining_ && !replace && want == applied_)) return Result::kUnchanged;
    replacing_ |= replace;
    if (!draining_) {
      draining_ = true;
      deadline_ = now + kDrainLimit;
      begin();
    }
    if (Stopped()) return Result::kUnchanged;
    retire();
    const auto completion = now >= deadline_ ? Drain::kFailed : drain(deadline_);
    if (Stopped()) return Result::kUnchanged;
    if (completion == Drain::kPending) return Result::kDraining;
    if (completion == Drain::kFailed) {
      Stop();
      return Result::kDrainFailed;
    }
    draining_ = false;
    if (const bool replace_now = std::exchange(replacing_, false);
        (replace_now || want != applied_) && !apply(want, replace_now)) {
      // The old mode is unknown. It cannot accept markers or enter service
      // again, and any retry must install a fresh pass-through context.
      applied_ = {};
      replacing_ = true;
      refused_ = true;
      return Result::kRefused;
    }
    applied_ = want;
    return Result::kSettled;
  }

 private:
  XellMode requested_;
  XellMode applied_;
  Clock::time_point deadline_{};
  std::atomic<bool> stopped_{true};
  bool draining_ = false;
  bool replacing_ = false;
  bool refused_ = false;
};

inline void RequestFgHandover(XellFgHandover& handover, XellPacing& pacing,
                              bool wanted, bool counting, bool blocks, bool has_context) {
  handover.RequestWithCounting(wanted, counting);
  if ((!wanted || !handover.Ready()) && !blocks && (!has_context || pacing.SafeToRestore())) {
    handover.ReleaseAfterXellDrain();
  }
}

template <typename Pause>
void BeginXellDrain(XellPacing& pacing, XellPacingState& state, bool suspended, Pause pause) {
  if (suspended && pacing.Stopped()) return;
  if (!suspended) {
    pacing.Stop();
    state.Stop();
  } else if (!pacing.Stopped()) {
    state.SetDraining(true);
  }
  pause();
}

template <typename Context>
bool RetireUnavailableXell(XellPacing& pacing, XellPacingState& state, bool quiesced,
                           std::shared_ptr<Context>& context, bool proxy, bool gpu_idle,
                           std::shared_ptr<Context>& retiring) {
  if (!pacing.NeedsRecovery() || state.BlocksSchedule() || !quiesced || proxy || !gpu_idle ||
      (context && context.use_count() != 1)) return false;
  retiring = std::move(context);
  pacing.Restart();
  return true;
}

}  // namespace mcla::gpu::latency
