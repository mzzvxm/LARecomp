// The names the log gives a host's answer to a join request. No game, no SDK, no network.
#include "join_answer.h"

#include <cstdio>
#include <cstring>

int main() {
    using larecomp::online::JoinAnswerName;
    struct Case {
        uint32_t code;
        uint8_t detail;
        const char* name;
    };
    const Case cases[] = {
        {0, 0, "not taking players"},
        {1, 0, "full"},
        {2, 'B', "removed from this game earlier"},
        {2, 0, "turned down"},
        {2, 'Y', "turned down"},
        {3, 0, "accepted"},
        {4, 0, "unknown"},
        {0xFFFFFFFFu, 'B', "unknown"},
    };
    int failures = 0;
    for (const Case& c : cases) {
        const char* got = JoinAnswerName(c.code, c.detail);
        if (std::strcmp(got, c.name) == 0) continue;
        std::fprintf(stderr, "FAIL: code %u detail %u is \"%s\", not \"%s\"\n", c.code, c.detail, got, c.name);
        ++failures;
    }
    using larecomp::online::JoinSetupStepName;
    using larecomp::online::JoinStepName;
    auto same = [&](const char* got, const char* want) {
        if (std::strcmp(got, want) == 0) return;
        std::fprintf(stderr, "FAIL: step is \"%s\", not \"%s\"\n", got, want);
        ++failures;
    };
    same(JoinSetupStepName(1), "its own session was not created");
    same(JoinSetupStepName(2), "the question about the room's settings could not be asked");
    same(JoinSetupStepName(3), "no usable settings came from the host");
    same(JoinSetupStepName(5), "the room's settings were not taken over");
    same(JoinSetupStepName(4), "unknown");
    same(JoinStepName(2), "the request to join was not sent");
    same(JoinStepName(3), "no acceptance from the host");
    same(JoinStepName(1), "the game could not get ready for the room");
    same(JoinStepName(4), "the game refused the host's acceptance");
    same(JoinStepName(5), "the acceptance was not taken over");
    same(JoinStepName(6), "unknown");
    larecomp::online::JoinLogBudget budget;
    auto check = [&](bool ok, const char* what) {
        if (ok) return;
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    };
    constexpr uint32_t kLines = larecomp::online::JoinLogBudget::kLines;
    constexpr uint64_t kWindow = larecomp::online::JoinLogBudget::kWindowMs;
    uint32_t left_out = 7;
    uint32_t written = 0;
    for (uint32_t i = 0; i < kLines + 100; ++i) written += budget.Take(kWindow + i, left_out) ? 1 : 0;
    check(written == kLines, "a burst writes only the lines of one window");
    check(left_out == 0, "nothing was left out before the lines that were written");
    check(!budget.Take(2 * kWindow - 1, left_out), "still the same window");
    check(budget.Take(2 * kWindow, left_out), "a new window writes again");
    check(left_out == 101, "and says how many were left out");
    check(budget.Take(2 * kWindow + 1, left_out) && left_out == 0, "once");
    std::printf(failures ? "join answer: %d failed\n" : "join answer: all passed\n", failures);
    return failures ? 1 : 0;
}
