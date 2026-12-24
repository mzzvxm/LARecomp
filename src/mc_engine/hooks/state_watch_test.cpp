// Check of state_watch.h. Exit 0 = passed.
#include <cstdio>
#include <cstring>

#include "state_watch.h"

namespace {
int failures = 0;
void Check(bool ok, const char* what) {
    if (!ok) {
        ++failures;
        std::printf("FAIL: %s\n", what);
    }
}
}  // namespace

int main() {
    using mc::state_watch::Change;
    using mc::state_watch::GuestText;

    uint8_t memory[64] = {};
    std::memcpy(memory + 8, "Array overrun", 14);
    std::memcpy(memory + 32, "a\nb\x01", 5);
    Check(GuestText(memory, 8) == "Array overrun", "a string is read to its end");
    Check(GuestText(memory, 8, 5) == "Array", "a long string is cut");
    Check(GuestText(memory, 32) == "a?b?", "control characters cannot break the log line");
    Check(GuestText(memory, 0).empty(), "address 0 is not read");

    Change flag(false);
    Check(!flag.To(false), "the starting value is not news");
    Check(flag.To(true), "a change is news");
    Check(!flag.To(true), "the same value again is not");
    Check(flag.To(false), "the change back is");

    if (failures == 0) std::printf("state_watch: passed\n");
    return failures != 0;
}
