// The rules of part_attach_guard.h. Exit 0 = passed.
#include <cstdio>

#include "mc_engine/hooks/part_attach_guard.h"

int main() {
    using namespace larecomp::part_attach;
    int failed = 0;
    const auto check = [&](bool ok, const char* what) {
        if (!ok) {
            std::printf("FAILED: %s\n", what);
            ++failed;
        }
    };
    const uint32_t car = 0x40000000;
    // The two instance arrays of the attach, at car+6740 and car+6960.
    check(InstanceAt(car, 0, 1) == car + 6740, "the first array");
    check(InstanceAt(car, 0, 0) == car + 6960, "the second array");
    check(InstanceAt(car, 6, 0) == car + 6984, "slot 6 of the second array");
    check(InstanceAt(car, 3, 0x100) == car + 6972, "only the low byte of r7 chooses");

    const Missing absent = OnMissingInstance(false, 0);
    check(!absent.report && !absent.redo, "a part that is not there is nothing to report or redo");
    const Missing first = OnMissingInstance(true, 0);
    check(first.report && first.redo, "a part that is there is reported and attached again");
    check(OnMissingInstance(true, kRedoLimit - 1).redo, "up to the limit");
    const Missing spent = OnMissingInstance(true, kRedoLimit);
    check(!spent.report && !spent.redo, "past the limit the car is left alone, and the log too");

    check(StartsCountAgain(true, false, false), "a pending attach that ran clean starts the count again");
    check(!StartsCountAgain(false, false, false), "a call with nothing pending does not");
    check(!StartsCountAgain(true, true, false), "nor one that did not run yet");
    check(!StartsCountAgain(true, false, true), "nor one that met a missing instance");

    if (!failed) std::printf("part_attach_guard: passed\n");
    return failed ? 1 : 0;
}
