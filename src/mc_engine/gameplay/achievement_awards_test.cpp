// The catch-up rule of achievement_awards_core.h. Exit 0 = passed.
#include <cstdio>
#include <set>
#include <vector>

#include "achievement_awards_core.h"

namespace {

int failures = 0;

void Check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

}  // namespace

int main() {
    using larecomp::Award;
    std::set<uint32_t> unlocked = {2};
    const auto is_unlocked = [&](uint32_t id) { return unlocked.count(id) != 0; };
    const std::vector<Award> awards = {{1, true}, {2, true}, {3, false}};

    larecomp::AwardCatchUp catch_up;
    Check(catch_up.Look(awards, is_unlocked).empty(), "nothing is unlocked at the first look");
    Check(catch_up.Look(awards, is_unlocked) == std::vector<uint32_t>{1}, "delivered and locked twice is unlocked");
    unlocked.insert(1);
    Check(catch_up.Look(awards, is_unlocked).empty(), "an unlocked one is left alone");

    // The game marks an award delivered before its write arrives: the write wins.
    larecomp::AwardCatchUp racing;
    Check(racing.Look({{4, true}}, is_unlocked).empty(), "just delivered");
    unlocked.insert(4);
    Check(racing.Look({{4, true}}, is_unlocked).empty(), "written by the game meanwhile");

    // Another save: what was seen before is forgotten when it leaves the list.
    larecomp::AwardCatchUp other;
    other.Look({{5, true}}, is_unlocked);
    other.Look({}, is_unlocked);
    Check(other.Look({{5, true}}, is_unlocked).empty(), "an entry that left the list starts again");

    if (failures == 0) std::printf("achievement_awards_test passed\n");
    return failures == 0 ? 0 : 1;
}
