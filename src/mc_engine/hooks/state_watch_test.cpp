// Check of state_watch.h. Exit 0 = passed.
#include <bit>
#include <cstdio>
#include <cstring>
#include <map>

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

    // A car manager with one car in slot 0 of each list, in a fake memory.
    using mc::state_watch::LocalCarDamagedOut;
    std::map<uint32_t, uint32_t> words;
    const auto read = [&words](uint32_t a) { return words.count(a) ? words[a] : 0u; };
    const auto damage = [&words](float current) { words[0x40003024] = std::bit_cast<uint32_t>(current); };
    Check(!LocalCarDamagedOut(read, false), "no manager, no answer");
    words[0x82874374] = 0x40000000;
    Check(!LocalCarDamagedOut(read, false), "an empty list, no answer");
    words[0x40000084] = 1;           // main list count
    words[0x40000008] = 0x40001000;  // main list, slot 0
    words[0x40001030] = 0x40002000;  // car -> instance
    words[0x40002014] = 0x40003000;  // instance -> damage
    words[0x40003008] = 0x40004000;  // damage -> limits
    words[0x40004018] = std::bit_cast<uint32_t>(100.0f);
    damage(99.0f);
    Check(LocalCarDamagedOut(read, false) == false, "under the limit the car runs");
    damage(100.0f);
    Check(LocalCarDamagedOut(read, false) == true, "at the limit it is damaged out");
    Check(!LocalCarDamagedOut(read, true), "the other list is its own");
    words[0x40000104] = 1;
    words[0x40000088] = 0x40001000;
    Check(LocalCarDamagedOut(read, true) == true, "slot 0 of the other list");
    words[0x40004018] = 0;
    Check(!LocalCarDamagedOut(read, false), "a car with no limit says nothing");
    words[0x40002014] = 0;
    Check(!LocalCarDamagedOut(read, false), "a car with no damage object says nothing");

    if (failures == 0) std::printf("state_watch: passed\n");
    return failures != 0;
}
