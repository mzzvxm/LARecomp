// Check of the TIS Modular rims unlock rule (tis_rims_unlock.h). A program of
// its own: no ReXGlue, no guest and no game; exits 0 when every check holds.
//
//   cmake --build <build dir> --target larecomp_tis_rims_unlock_test
//   <build dir>/larecomp_tis_rims_unlock_test

#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "tis_rims_unlock.h"

using namespace mcla::hooks;

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAIL %s\n", what);
    }
}

}  // namespace

int main() {
    Check(TisRimsUnlockStatValue(0) == 1u, "fresh or offline profile (tREW[1] == 0) answers unlocked");
    Check(TisRimsUnlockStatValue(1) == 1u, "profile with prize (tREW[1] == 1) stays unlocked");
    Check(TisRimsUnlockStatValue(7) == 7u, "arbitrary non-zero stat value is preserved");

    Check((TisRimsMenuStateFlags(kTisRimsHiddenBit, 0) & kTisRimsHiddenBit) == 0,
          "hidden bit is cleared when tREW[1] is 0");
    Check(TisRimsMenuStateFlags(0x12345678u | kTisRimsHiddenBit, 0) == (0x12345678u & ~kTisRimsHiddenBit),
          "other UI state flag bits are preserved when clearing hidden bit");
    Check(TisRimsMenuStateFlags(0x00000201u, 1) == 0x00000201u,
          "already visible UI state stays visible when prize is already won");

    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
