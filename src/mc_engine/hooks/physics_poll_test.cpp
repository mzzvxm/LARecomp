#include "physics_poll.h"

#include <cstdio>

namespace {

using mcla::hooks::PhysicsPollAction;
using mcla::hooks::PhysicsPollBackoff;

constexpr bool CheckPollSequence() {
    unsigned worker = 0;
    for (unsigned i = 0; i < 16; ++i) {
        if (PhysicsPollBackoff(0, true, worker) != PhysicsPollAction::kPause) return false;
    }
    for (unsigned i = 0; i < 16; ++i) {
        if (PhysicsPollBackoff(0, true, worker) != PhysicsPollAction::kYield) return false;
    }
    if (PhysicsPollBackoff(0, true, worker) != PhysicsPollAction::kSleep || worker != 32) return false;
    if (PhysicsPollBackoff(-1, true, worker) != PhysicsPollAction::kSleep || worker != 32) return false;

    unsigned other = 0;
    if (PhysicsPollBackoff(0, true, other) != PhysicsPollAction::kPause || worker != 32) return false;
    if (PhysicsPollBackoff(4, true, worker) != PhysicsPollAction::kContinue || worker != 0) return false;
    if (PhysicsPollBackoff(0, true, worker) != PhysicsPollAction::kPause) return false;
    if (PhysicsPollBackoff(0, false, worker) != PhysicsPollAction::kContinue || worker != 0) return false;
    if (PhysicsPollBackoff(0, false, other) != PhysicsPollAction::kContinue || other != 0) return false;
    return true;
}

static_assert(CheckPollSequence());

}  // namespace

int main() {
    std::puts("physics_poll_test: all checks passed");
    return 0;
}
