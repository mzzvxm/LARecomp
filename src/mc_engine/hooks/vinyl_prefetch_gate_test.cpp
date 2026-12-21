#include "vinyl_prefetch_policy.h"
#include <chrono>
#include <cstdio>
using mc::vinyl_prefetch::Decision;
using mc::vinyl_prefetch::PlanReach;
using mc::vinyl_prefetch::ReachPlan;
using mc::vinyl_prefetch::Run;
using Clock = std::chrono::steady_clock;
static int checks = 0;
static int failures = 0;
static void Check(bool ok, const char* what) {
    ++checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}
int main() {
    const auto t0 = Clock::time_point{} + std::chrono::seconds(10);
    Run run;
    Decision d = run.Step(100, t0, false, true, 16);
    Check(d.want == 16 && !d.paused && !d.gave_up && !d.keep_held,
          "a flag at the first sync of a regen is stale and prefetch still runs");
    d = run.Step(100, t0 + std::chrono::milliseconds(1), true, true, 16);
    Check(d.want == 16 && !d.paused, "a flag still set before any clean sync stays stale");
    d = run.Step(100, t0 + std::chrono::milliseconds(2), true, false, 16);
    Check(d.want == 16 && !d.paused, "the first clean sync arms allocation failures");
    d = run.Step(100, t0 + std::chrono::milliseconds(3), true, true, 16);
    Check(d.want == 0 && d.paused && d.keep_held && !d.gave_up,
          "after arming, an allocation failure pauses and keeps held shapes");
    d = run.Step(100, t0 + std::chrono::milliseconds(4), true, false, 16);
    Check(d.want == 16 && !d.paused && !d.gave_up && !d.keep_held,
          "prefetch resumes on the next clean frame without a give-up");
    d = run.Step(100, t0 + std::chrono::milliseconds(5), true, false, 0);
    Check(d.want == 0 && !d.paused && !d.gave_up, "a zero budget asks for nothing");
    d = run.Step(100, t0 + std::chrono::milliseconds(6), true, false, 16);
    Check(d.want == 16, "a positive budget returns after zero");
    Run stalled;
    d = stalled.Step(200, t0, true, false, 16);
    Check(d.want == 16 && !d.gave_up, "a new regen starts prefetching");
    d = stalled.Step(200, t0 + std::chrono::milliseconds(2900), true, false, 16);
    Check(d.want == 16 && !d.gave_up, "a short pause is not a stall");
    d = stalled.Step(200, t0 + std::chrono::milliseconds(3100), true, false, 16);
    Check(d.want == 0 && d.gave_up && !d.paused && !d.keep_held,
          "a stall over 3 s ends prefetch for this regen");
    d = stalled.Step(201, t0 + std::chrono::milliseconds(3200), true, false, 16);
    Check(d.want == 0 && d.gave_up, "progress after a give-up does not restart it");
    stalled.Reset();
    d = stalled.Step(201, t0 + std::chrono::milliseconds(3300), true, false, 16);
    Check(d.want == 16 && !d.gave_up, "a new regen clears the give-up");
    Run resetArmed;
    resetArmed.Step(250, t0, true, false, 16);
    resetArmed.Reset();
    d = resetArmed.Step(251, t0 + std::chrono::milliseconds(1), true, true, 16);
    Check(d.want == 16 && !d.paused && !d.keep_held,
          "Reset clears armed so a flag at the next regen's first sync is stale");
    Run pausedStall;
    pausedStall.Step(260, t0, true, false, 16);
    d = pausedStall.Step(260, t0 + std::chrono::milliseconds(1), true, true, 16);
    Check(d.want == 0 && d.paused && d.keep_held && !d.gave_up,
          "a pause starts keeping held shapes");
    d = pausedStall.Step(260, t0 + std::chrono::milliseconds(3100), true, true, 16);
    Check(d.want == 0 && d.gave_up && !d.paused && !d.keep_held,
          "a stall while paused gives up and stops keeping held shapes");
    Run moving;
    moving.Step(300, t0, true, false, 16);
    d = moving.Step(301, t0 + std::chrono::milliseconds(2000), true, false, 16);
    d = moving.Step(301, t0 + std::chrono::milliseconds(3500), true, false, 16);
    Check(d.want == 16 && !d.gave_up, "a layer advance restarts the stall timer");
    d = moving.Step(301, t0 + std::chrono::milliseconds(5100), true, false, 16);
    Check(d.want == 0 && d.gave_up, "the stall timer counts from the last advance");
    const std::vector<uint16_t> held = {100, 200};
    const std::vector<uint16_t> desired = {200, 300, 300};
    ReachPlan plan = PlanReach(held, desired, false);
    Check(plan.held == std::vector<uint16_t>({200, 300}) &&
              plan.dropped == std::vector<uint16_t>({100}) &&
              plan.taken == std::vector<uint16_t>({300}),
          "normal path drops unreachable shapes and takes missing desired shapes once");
    plan = PlanReach(held, desired, true);
    Check(plan.held == held && plan.dropped.empty() && plan.taken.empty(),
          "keep_held leaves held shapes alone and drops/takes nothing");
    plan = PlanReach(held, {}, true);
    Check(plan.held == held && plan.dropped.empty() && plan.taken.empty(),
          "keep_held keeps held shapes even with no desired shapes");
    plan = PlanReach(held, {}, false);
    Check(plan.held.empty() && plan.dropped == held && plan.taken.empty(),
          "normal path drops every held shape when none are desired");
    plan = PlanReach({}, desired, false);
    Check(plan.held == std::vector<uint16_t>({200, 300}) &&
              plan.dropped.empty() && plan.taken == std::vector<uint16_t>({200, 300}),
          "normal path takes desired shapes when nothing is held");
    if (failures == 0) {
        std::printf("vinyl_prefetch_gate_test: %d checks, 0 failed\n", checks);
    } else {
        std::printf("vinyl_prefetch_gate_test: %d checks, %d failed\n", checks, failures);
    }
    return failures ? 1 : 0;
}
