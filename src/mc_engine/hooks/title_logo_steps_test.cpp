#include "title_logo_steps.h"

#include <cstdio>

int main() {
    using mc::title_logo::kMaxSteps;
    using mc::title_logo::StepToLogo;
    int failed = 0;
    auto check = [&](bool ok, const char* what) {
        if (!ok) {
            std::printf("FAIL: %s\n", what);
            ++failed;
        }
    };

    // Runs a movie that sets the variable to `value` at the given step (never for a step past the cap).
    auto run = [](uint32_t sets_at, int value, uint32_t& stepped) {
        stepped = 0;
        return StepToLogo([&] { return stepped >= sets_at ? value : 0; }, [&] { ++stepped; });
    };

    uint32_t stepped = 0;
    auto r = run(661, 1, stepped);
    check(r.reached && r.steps == 661 && stepped == 661, "stops on the step that sets the variable");
    r = run(43, -1, stepped);
    check(r.reached && stepped == 43, "any value but 0 counts");
    r = run(0, 1, stepped);
    check(r.reached && stepped == 0, "a movie already there is not stepped");
    r = run(kMaxSteps, 1, stepped);
    check(r.reached && stepped == kMaxSteps, "the last allowed step still counts");
    r = run(kMaxSteps + 1, 1, stepped);
    check(!r.reached && r.steps == kMaxSteps && stepped == kMaxSteps, "a movie that never sets it ends at the cap");
    return failed == 0 ? 0 : 1;
}
