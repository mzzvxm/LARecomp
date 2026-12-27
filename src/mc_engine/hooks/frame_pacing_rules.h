#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace mc::pacing::rules {

constexpr bool Wanted(bool enabled, bool real_delta, bool fixed_step, bool schedules, bool xell_slept) {
    return enabled && real_delta && !fixed_step && schedules && !xell_slept;
}

inline constexpr double kLatencyStartMs = 20.0;  // Initial update-to-present latency before learning.
inline constexpr double kLatencyMinMs = 4.0;  // Floor on the requested latency.
inline constexpr double kLatencyMaxMs = 45.0;  // Ceiling on the requested latency.
inline constexpr double kNeedMarginMs = 0.5;  // Headroom above the 98th percentile readiness age.
inline constexpr double kCouplingMarginMs = 1.5;  // Headroom below median age plus one average step.
inline constexpr double kRiseMsPerFrame = 1.0;  // Maximum upward change per update.
inline constexpr double kFallMsPerFrame = 0.1;  // Maximum downward change per update.
inline constexpr double kStepAverage = 0.05;  // Weight of the latest step after initialization.
inline constexpr uint32_t kLatencySamples = 128;  // Size of the readiness history.
inline constexpr uint32_t kLatencySamplesToDecide = 16;  // Minimum history for choosing latency.
inline constexpr double kGpuLateDecay = 0.995;  // Per-update decay of display feedback.

// Carries a frame's planned time from the game's hand-over, where the render
// thread takes the update that just ran, to that frame's swap. The swap cannot
// tell from the update thread's clock reads whether a time is due to it: the
// driver's low latency wait comes before the read, and can outlast the render
// thread's whole frame. A swap left without its time goes out at once, right
// behind the frame before it.
template <typename Target>
class FrameTarget {
 public:
  void HandOver(Target planned) { handed_.store(planned, std::memory_order_release); }
  // Once for each hand-over: a later swap of no new frame gets no time.
  Target TakeAtSwap() { return handed_.exchange(Target{}, std::memory_order_acq_rel); }

 private:
  std::atomic<Target> handed_{};
};

// Recent targets and readiness reports for the update-to-screen plan.
struct Plan {
    struct Planned {
        int64_t target = 0;
        int64_t start = 0;
    };
    bool active = false;
    int64_t refresh_period = 0;
    int64_t refresh_mode = 0;
    int64_t ideal_target = 0;
    bool refresh_phase_known = false;
    bool skipped_refresh = false;
    bool whole_refreshes = false;  // on the refresh grid, the limit's period is a whole number of refreshes
    int64_t target = 0;
    double latency = 0;   // QPC ticks
    double step = 0;      // exponential average, QPC ticks
    Planned planned[64] = {};
    uint32_t planned_next = 0;
    float samples[kLatencySamples] = {};  // milliseconds
    uint32_t sample_count = 0;
    uint32_t sample_next = 0;
    double gpu_late_ms = 0;
    int queue_late = 0;        // frames in a row that reached the screen whole refreshes behind
    int queue_depth = 0;       // how many refreshes behind the last of them was
    int queue_given = 0;       // that number when a refresh was last given up; 0 once a frame is on time
    int64_t queue_target = 0;  // frames planned up to here were in line before it was given up
    int queue_wait = 0;        // the frames in a row the next one takes; 0: kQueueFrames
    int queue_calm = 0;        // frames on screen since the last one
    double need_ms = 0;
    double bound_ms = 0;
    int64_t last_log = 0;
    uint64_t reanchors = 0;
};

inline int64_t StartOf(const Plan& plan, int64_t target) {
    for (const auto& frame : plan.planned) {
        if (frame.target == target) return frame.start;
    }
    return 0;
}

inline bool NoteReady(Plan& plan, double age_ms) {
    if (age_ms <= 0.0 || age_ms > 250.0) return false;
    plan.samples[plan.sample_next] = static_cast<float>(age_ms);
    plan.sample_next = (plan.sample_next + 1) % kLatencySamples;
    if (plan.sample_count < kLatencySamples) ++plan.sample_count;
    return true;
}

inline bool NoteScreen(Plan& plan, double late_ms) {
    if (late_ms <= 0.5 || late_ms >= 20.0) return false;
    plan.gpu_late_ms = std::max(plan.gpu_late_ms, late_ms);
    return true;
}

// A screen that held one image for a long time can leave frames waiting for it that
// were not in line before. Present paces the game to the screen, so they stay there:
// every frame after it reaches the screen whole refreshes behind its target. This many
// such frames in a row, and the plan gives up one refresh to shorten the line. Another
// is given up only if the frames measured since are less far behind, so a screen that
// is simply a refresh later than planned costs one refresh and no more.
//
// Where late frames keep coming, the line is what hides them, and draining it each
// time would show every one. So each refresh given up doubles the frames the next
// takes, up to kQueueFramesMost, until none has been given up for kQueueCalmFrames.
inline constexpr int kQueueFrames = 30;
inline constexpr int kQueueFramesMost = 1920;
inline constexpr int kQueueCalmFrames = 7200;
inline constexpr int kQueueDeepest = 3;  // refreshes behind; further is not a line of frames

// What the screen said of the frame planned for `target`: how late it was for the
// time it was to be shown, and how far behind that target it arrived.
inline void NoteShown(Plan& plan, int64_t target, double late_ms, double behind_ms, double ticks_per_ms,
                      bool drain) {
    if (target != 0 && target <= plan.queue_target) return;
    NoteScreen(plan, late_ms);
    const double refresh_ms = plan.refresh_period / ticks_per_ms;
    const int depth = refresh_ms > 0 && behind_ms > 0 && behind_ms < (kQueueDeepest + 0.5) * refresh_ms
                          ? static_cast<int>(behind_ms / refresh_ms + 0.5)
                          : 0;
    if (behind_ms < 0.5 * refresh_ms) plan.queue_given = 0;
    if (plan.queue_calm < kQueueCalmFrames && ++plan.queue_calm == kQueueCalmFrames) plan.queue_wait = 0;
    if (drain && target != 0 && depth > 0) {
        ++plan.queue_late;
        plan.queue_depth = depth;
    } else {
        plan.queue_late = 0;
    }
}

// A frame that was not ready by its target is late of itself, not for waiting.
inline void NoteNotReady(Plan& plan) { plan.queue_late = 0; }

struct Ages {
    double p50 = 0;
    double p98 = 0;
};

inline Ages Measure(const Plan& plan) {
    float sorted[kLatencySamples];
    std::copy_n(plan.samples, plan.sample_count, sorted);
    std::sort(sorted, sorted + plan.sample_count);
    return {sorted[plan.sample_count / 2], sorted[(plan.sample_count * 98) / 100]};
}

inline void ChooseLatency(Plan& plan, Ages ages, double ticks_per_ms) {
    // The 98th percentile of recent readiness ages budgets for all but the
    // slowest few frames. The renderer carries a miss forward to preserve
    // their display intervals. Display feedback covers delay past the flip.
    const double need = ages.p98 + kNeedMarginMs + plan.gpu_late_ms;
    // Cap the latency just below a typical frame's readiness age plus one
    // step. Beyond that, a held image is still pending at the next swap and
    // can hold up the guest. Following lateness alone let latency run up and
    // reduced the measured frame rate by 15%.
    double bound = kLatencyMaxMs;
    if (plan.step > 0.0) bound = std::min(bound, ages.p50 + plan.step / ticks_per_ms - kCouplingMarginMs);
    const double wanted = std::clamp(std::min(need, bound), kLatencyMinMs, kLatencyMaxMs) * ticks_per_ms;
    const double rise = kRiseMsPerFrame * ticks_per_ms;
    const double fall = kFallMsPerFrame * ticks_per_ms;
    plan.latency += std::clamp(wanted - plan.latency, -fall, rise);
    plan.need_ms = need;
    plan.bound_ms = bound;
}

inline int64_t Advance(Plan& plan, int64_t now, int64_t period, double ticks_per_ms) {
    int64_t target = now + static_cast<int64_t>(plan.latency);
    int64_t step = 0;
    if (plan.active) {
        target = std::max(target, plan.target + period);
        step = target - plan.target;
        // Keep load screens and stalls out of the recent step average.
        if (step < 250.0 * ticks_per_ms) {
            plan.step = plan.step > 0.0 ? plan.step + kStepAverage * (step - plan.step) : step;
        }
    }
    plan.target = target;
    plan.active = true;
    plan.planned[plan.planned_next] = {target, now};
    plan.planned_next = (plan.planned_next + 1) % 64;
    return step;
}

// A limit that is a whole number of blanks to within a fifth of a percent follows the
// screen: 30 FPS on 59.94 Hz is two blanks. Kept as its own clock, it would fall a
// blank out of step every few seconds and show one frame for a different time. A limit
// one FPS below a fast screen (359 on 360) stays what it is: variable refresh needs it.
inline int64_t FollowRefresh(int64_t period, int64_t refresh) {
    if (refresh <= 0) return period;
    const int64_t blanks = std::max<int64_t>(1, (period + refresh / 2) / refresh);
    const int64_t whole = blanks * refresh;
    const int64_t off = whole > period ? whole - period : period - whole;
    return off <= whole / 500 ? whole : period;
}

// Quantize the cumulative ideal time, retaining the fractional refresh remainder.
inline int64_t AdvanceRefresh(Plan& plan, int64_t now, int64_t period, double ticks_per_ms,
                              int64_t refresh, int64_t phase, int64_t mode = 0) {
    plan.skipped_refresh = false;
    plan.whole_refreshes = false;
    const bool phase_known = phase > 0;
    const int64_t mode_key = mode ? mode : refresh;
    if (plan.refresh_mode != mode_key || (refresh > 0 && phase_known != plan.refresh_phase_known)) {
        plan.active = false;
        plan.refresh_mode = mode_key;
    }
    plan.refresh_period = refresh;
    plan.refresh_phase_known = phase_known;
    period = FollowRefresh(period, refresh);
    if (refresh <= 0 || !phase_known) return Advance(plan, now, std::max(period, refresh), ticks_per_ms);
    plan.whole_refreshes = period <= refresh || period % refresh == 0;
    const int64_t earliest = now + static_cast<int64_t>(plan.latency);
    const auto boundary = [phase, refresh](int64_t t) {
        const int64_t delta = t - phase;
        // C++ truncation toward zero already rounds negative deltas up.
        return phase + (delta > 0 ? (delta + refresh - 1) / refresh : delta / refresh) * refresh;
    };
    if (!plan.active) {
        plan.ideal_target = earliest;
        plan.target = boundary(earliest);
        plan.active = true;
        plan.planned[plan.planned_next] = {plan.target, now};
        plan.planned_next = (plan.planned_next + 1) % 64;
        return 0;
    }
    const int64_t ideal = plan.ideal_target + std::max(period, refresh);
    const int64_t scheduled = std::max(boundary(ideal), boundary(plan.target + refresh / 2));
    plan.ideal_target = std::max(ideal, earliest);
    // A later readiness estimate only absorbs a miss if it crosses a blank
    // beyond the one the cap would have selected anyway.
    int64_t next = earliest > scheduled ? boundary(earliest) : scheduled;
    // Never where the game does not hold the limit: nothing waits in line there.
    if (plan.whole_refreshes && plan.queue_late >= std::max(plan.queue_wait, kQueueFrames) &&
        (plan.queue_given == 0 || plan.queue_depth < plan.queue_given) &&
        plan.step <= 1.02 * std::max(period, refresh)) {
        plan.queue_target = next;
        next += refresh;
        plan.ideal_target += refresh;  // or a longer limit takes the refresh straight back
        plan.queue_given = plan.queue_depth;
        plan.queue_late = 0;
        plan.queue_wait = std::min(2 * std::max(plan.queue_wait, kQueueFrames), kQueueFramesMost);
        plan.queue_calm = 0;
        plan.gpu_late_ms = 0;  // the wait in line was read as GPU time
    }
    const int64_t step = next - plan.target;
    plan.target = next;
    if (step < 250.0 * ticks_per_ms) {
        plan.step = plan.step > 0.0 ? plan.step + kStepAverage * (step - plan.step) : step;
    }
    // Only break the hold near the display rate (at least 80% on average)
    // when a half-refresh submission delay would reach the latency ceiling.
    // With more headroom the hold preserves spacing after a spike.
    plan.skipped_refresh = next > scheduled && plan.step <= 1.25 * refresh &&
                           plan.latency + refresh / 2.0 >= kLatencyMaxMs * ticks_per_ms;
    plan.planned[plan.planned_next] = {plan.target, now};
    plan.planned_next = (plan.planned_next + 1) % 64;
    return step;
}

// Whether this update's frame goes out at its own time, whatever the frames before
// it were late by. Where every frame has the same whole number of refreshes, the
// swap chain's queue already gives a late frame and the next one a refresh each.
// Holding the next one back by the miss as well stalls the game's next hand-over,
// that frame is late too, and the lateness repeats. A limit between whole numbers
// keeps the lateness: it is what keeps a long step on screen for long enough.
inline bool DropsCarry(const Plan& plan, bool carry_missed_refresh) {
    return plan.skipped_refresh || (plan.whole_refreshes && !carry_missed_refresh);
}

// Feed the reports for previous frames before choosing this update's target.
template <typename FeedReports, typename ReadPeriod>
int64_t Update(Plan& plan, int64_t now, double ticks_per_ms, FeedReports feed_reports,
               ReadPeriod read_period, int64_t refresh = 0, int64_t phase = 0, int64_t mode = 0) {
    if (plan.latency <= 0.0) plan.latency = kLatencyStartMs * ticks_per_ms;
    feed_reports();
    plan.gpu_late_ms *= kGpuLateDecay;
    if (plan.sample_count >= kLatencySamplesToDecide) ChooseLatency(plan, Measure(plan), ticks_per_ms);
    const int64_t period = read_period();
    // A skipped hold can let the target outrun the deadline wait's 100 ms
    // horizon. Reanchor, but allow the lead a held plan keeps: two cap steps,
    // the hold's refresh rounding and the learned latency.
    const int64_t horizon = std::max(static_cast<int64_t>(100.0 * ticks_per_ms),
        2 * std::max(period, refresh) + refresh + static_cast<int64_t>(plan.latency));
    if (plan.active && plan.target > now && plan.target - now > horizon) {
        plan.active = false;
        ++plan.reanchors;
    }
    return AdvanceRefresh(plan, now, period, ticks_per_ms, refresh, phase, mode);
}

}  // namespace mc::pacing::rules
