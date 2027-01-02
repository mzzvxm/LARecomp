// larecomp_race_rules_test: the rules' block, without the game. Exit 0 = passed.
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
    Check(kDefault.two_wheels && !kDefault.hydraulics && !kDefault.shifting, "the defaults");
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
