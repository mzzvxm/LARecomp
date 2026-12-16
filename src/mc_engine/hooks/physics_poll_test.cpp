#include "physics_poll.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

using mcla::hooks::PhysicsPollAction;
using mcla::hooks::PhysicsPollBackoff;

union TestRegister {
    int32_t s32;
    uint32_t u32;
    uint64_t u64;
};

struct RecordingSink {
    std::vector<PhysicsPollAction>& actions;
    void DoPause() { actions.push_back(PhysicsPollAction::kPause); }
    void DoYield() { actions.push_back(PhysicsPollAction::kYield); }
    void DoSleep() { actions.push_back(PhysicsPollAction::kSleep); }
};

void Check(bool condition, const char* message) {
    if (!condition) {
        std::fprintf(stderr, "FAIL %s\n", message);
        std::exit(1);
    }
}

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
    TestRegister claim{};
    TestRegister producer{};
    claim.u64 = 0xAABBCCDD00000000ull;
    producer.u64 = 0x1122334400000001ull;
    const uint64_t claim_before = claim.u64;
    const uint64_t producer_before = producer.u64;
    unsigned empty_claims = 0;
    std::vector<PhysicsPollAction> actions;
    RecordingSink sink{actions};
    for (unsigned i = 0; i < 33; ++i) {
        mcla::hooks::InvokePhysicsPairPoll(claim, producer, empty_claims, sink);
        Check(claim.u64 == claim_before, "claim register remains unchanged");
        Check(producer.u64 == producer_before, "producer register remains unchanged");
    }
    Check(actions.size() == 33, "every hook call reaches the action sink");
    for (unsigned i = 0; i < 16; ++i) Check(actions[i] == PhysicsPollAction::kPause, "pause action reaches sink");
    for (unsigned i = 16; i < 32; ++i) Check(actions[i] == PhysicsPollAction::kYield, "yield action reaches sink");
    Check(actions[32] == PhysicsPollAction::kSleep, "sleep action reaches sink");

    claim.s32 = 1;
    const uint64_t claim_before_continue = claim.u64;
    const size_t actions_before_continue = actions.size();
    mcla::hooks::InvokePhysicsPairPoll(claim, producer, empty_claims, sink);
    Check(actions.size() == actions_before_continue && empty_claims == 0,
          "a positive claim resumes work without dispatching a wait action");
    Check(claim.u64 == claim_before_continue && producer.u64 == producer_before,
          "the resume action also preserves both argument registers");
    std::puts("physics_poll_test: runtime register and sink checks passed");
    return 0;
}
