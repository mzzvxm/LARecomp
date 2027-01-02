// larecomp_race_rules_test: the rules' block and the boost gate, without the game. Exit 0 = passed.
#include <cstdio>
#include <initializer_list>

#include "race_rules_core.h"

using namespace larecomp::race_rules;

static int g_failed = 0, g_checks = 0;
static void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) { ++g_failed; std::printf("FAILED: %s\n", what); }
}

int main() {
    for (int bits = 0; bits < 8; ++bits) {
        for (const uint8_t heavy : {0x00, 0x80}) {
            uint8_t block[28] = {};
            block[4] = heavy;
            const Rules rules{(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0};
            Write(block, rules);
            Check(Read(block) == rules, "the rules come back as written");
            Check((block[4] & 0x80) == heavy, "the game's own bit stays");
            bool others = true;
            for (int i = 0; i < 28; ++i) others &= i == 4 || i == 7 || block[i] == 0;
            Check(others, "no other byte changes");
        }
    }
    for (const uint8_t fill : {0x00, 0xFF, 0xCD, 0x5A, 0xA7}) {
        uint8_t block[28];
        for (uint8_t& b : block) b = fill;
        Check(Read(block) == kEverything, "a block without the mark allows everything");
    }
    for (int bits = 0; bits < 8; ++bits) {
        Rules rules;
        Check(FromRoomValue(RoomValue(uint8_t(bits)), &rules), "a room's rules are known");
        Check(rules == Rules{(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0}, "and come back as sent");
    }
    for (const uint32_t other : {0u, 1u, 7u, 0x5A08u, 0x15A00u, 0xFFFFFFFFu}) {
        Rules rules;
        Check(!FromRoomValue(other, &rules) && rules == kDefault, "another value is not taken for them");
    }
    Check(kDefault.two_wheels && !kDefault.hydraulics && !kDefault.shifting, "the defaults");

    BoostGate gate;
    const auto run = [&gate](float speed, int gear, float throttle = 1.0f) { gate.Step(speed, throttle, gear); };
    for (int i = 0; i < 200; ++i) {
        run(0, 2, 0);
        Check(gate.Coast(), "standing on the grid keeps it full");
    }
    run(0.1f, 2);
    float speed = 8;
    for (int gear = 3; gear <= 7; ++gear, speed += 10) {
        run(speed, gear);
        Check(gate.GearChange(speed, gear), "every gear on the way up");
    }
    int given = 0;
    for (int i = 0; i < 40; ++i, speed += 0.2f) {
        run(speed, 6 + i % 2);
        given += gate.GearChange(speed, 6 + i % 2);
    }
    Check(given == 0, "down and up again gives nothing");
    given = 0;
    for (int i = 0; i < 40; ++i) {
        run(speed, 7, 0);
        given += gate.Coast();
        run(speed, 7, 1);
    }
    Check(given == 0, "letting go of the throttle at speed gives nothing");
    const float corner = speed * 0.6f;
    for (float v = speed; v > corner; v -= 0.5f) run(v, 7, 0), gate.Coast();
    Check(gate.Coast(), "braking for a corner earns it");
    run(corner, 4, 0);
    Check(gate.GearChange(corner, 4), "and so does the gear for the corner");
    run(corner, 4);
    run(corner + 5, 5);
    Check(gate.GearChange(corner + 5, 5), "then up the gears again");
    Check(!gate.GearChange(corner + 5, 4), "but not back down");
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
