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
    std::printf(failures ? "join answer: %d failed\n" : "join answer: all passed\n", failures);
    return failures ? 1 : 0;
}
