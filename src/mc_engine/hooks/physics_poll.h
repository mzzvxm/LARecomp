#pragma once

#include <cstdint>
#include <utility>

namespace mcla::hooks {

enum class PhysicsPollAction { kContinue, kPause, kYield, kSleep };

template <typename Sink>
void DispatchPhysicsPollAction(PhysicsPollAction action, Sink&& sink) {
    switch (action) {
    case PhysicsPollAction::kContinue:
        break;
    case PhysicsPollAction::kPause:
        sink.DoPause();
        break;
    case PhysicsPollAction::kYield:
        sink.DoYield();
        break;
    case PhysicsPollAction::kSleep:
        sink.DoSleep();
        break;
    }
}

// Count only consecutive empty claims while the producer can still add pairs.
// Saturate so a delayed producer keeps the worker parked between attempts.
constexpr PhysicsPollAction PhysicsPollBackoff(int32_t claimed, bool producer_active,
                                               unsigned& empty_claims) {
    constexpr unsigned kPausePolls = 16;
    constexpr unsigned kYieldPolls = 16;
    if (claimed > 0 || !producer_active) {
        empty_claims = 0;
        return PhysicsPollAction::kContinue;
    }
    if (empty_claims >= kPausePolls + kYieldPolls) {
        return PhysicsPollAction::kSleep;
    }
    return ++empty_claims <= kPausePolls ? PhysicsPollAction::kPause : PhysicsPollAction::kYield;
}

// The hook only observes the two argument registers. Keep the decision and its
// action handoff in one callable path so the host test exercises the same code.
template <typename ClaimRegister, typename ProducerRegister, typename Sink>
void InvokePhysicsPairPoll(ClaimRegister& claim, const ProducerRegister& producer_active,
                           unsigned& empty_claims, Sink&& sink) {
    const PhysicsPollAction action =
        PhysicsPollBackoff(claim.s32, producer_active.u32 != 0, empty_claims);
    DispatchPhysicsPollAction(action, std::forward<Sink>(sink));
}

}  // namespace mcla::hooks
