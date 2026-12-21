#include "vinyl_prefetch_policy.h"

#include <algorithm>

// Gate and progress watchdog, kept free of guest memory so the host test can
// drive every transition.
namespace mc::vinyl_prefetch {
namespace {
constexpr auto kStallLimit = std::chrono::seconds(3);
bool Contains(const std::vector<uint16_t>& list, uint16_t shape) {
    return std::find(list.begin(), list.end(), shape) != list.end();
}
}

ReachPlan PlanReach(const std::vector<uint16_t>& held, const std::vector<uint16_t>& desired,
                    bool keep_held) {
    ReachPlan plan;
    if (keep_held) {
        plan.held = held;
        return plan;
    }
    for (uint16_t shape : held) {
        if (Contains(desired, shape)) {
            plan.held.push_back(shape);
        } else {
            plan.dropped.push_back(shape);
        }
    }
    for (uint16_t shape : desired) {
        if (Contains(plan.held, shape)) continue;
        plan.held.push_back(shape);
        plan.taken.push_back(shape);
    }
    return plan;
}

void Gate::Reset() {
    gave_up = false;
    armed = false;
    paused = false;
}

int32_t Gate::Want(bool stalled, bool alloc_failed, int32_t budget) {
    if (stalled) gave_up = true;
    if (!alloc_failed) armed = true;
    paused = alloc_failed && armed;
    if (gave_up || paused) return 0;
    return budget > 0 ? budget : 0;
}

void Run::Reset() {
    gate.Reset();
    progress_key = ~0u;
    progress_at = {};
}

Decision Run::Step(uint32_t layer_key, std::chrono::steady_clock::time_point now, bool has_held,
                   bool alloc_failed, int32_t budget) {
    const bool advanced = layer_key != progress_key;
    if (advanced) {
        progress_key = layer_key;
        progress_at = now;
    }
    const bool stalled = has_held && !advanced && now - progress_at > kStallLimit;
    Decision decision;
    decision.want = gate.Want(stalled, alloc_failed, budget);
    decision.gave_up = gate.GaveUp();
    decision.paused = gate.PausedByAlloc();
    decision.keep_held = decision.paused;
    return decision;
}

}  // namespace mc::vinyl_prefetch
