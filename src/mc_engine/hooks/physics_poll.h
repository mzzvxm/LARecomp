#pragma once

#include <cstdint>

namespace mcla::hooks {

enum class PhysicsPollAction { kContinue, kPause, kYield, kSleep };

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

}  // namespace mcla::hooks
