// A check that needs no game and no driver: which modules the loader's notification pins (driver_module_pin.h).
// Build: cmake --build <build dir> --target larecomp_driver_module_pin_test, then run it; exit 0 = passed.
// On Windows, given the path of a real amdihk64.dll as the argument, it also loads and frees that file and checks the module
// is still mapped (pinned), and does the same with a module that is not on the list, which must go.

#include <cstdio>
#include <cstring>
#include <string>

#include "driver_module_pin.h"

#if defined(_WIN32)
#include <windows.h>
#endif

using larecomp::driver_pin::DescribeNote;
using larecomp::driver_pin::PinnedIndex;
using larecomp::driver_pin::ShouldPin;

namespace {

int g_checks = 0;
int g_failed = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            ++g_failed;                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                               \
    } while (0)

}  // namespace

int main(int argc, char** argv) {
    CHECK(ShouldPin(L"amdihk64.dll", 12));
    CHECK(ShouldPin(L"AMDIHK64.DLL", 12));
    CHECK(ShouldPin(L"AmdIhk64.dll", 12));
    CHECK(ShouldPin(L"amdihk64.dllXX", 12));      // counted, not ended
    CHECK(!ShouldPin(L"amdihk64.dll", 11));       // a prefix
    CHECK(!ShouldPin(L"amdihk64.dl", 11));
    CHECK(!ShouldPin(L"amdihk64.dllx", 13));      // longer
    CHECK(!ShouldPin(L"amdihk32.dll", 12));       // the 32-bit one is another process
    CHECK(!ShouldPin(L"amdxc64.dll", 11));        // the driver itself unloads as before
    CHECK(!ShouldPin(L"", 0));
    CHECK(!ShouldPin(L"x", 0));
    CHECK(PinnedIndex(L"amdihk64.dll", 12) == 0);
    CHECK(PinnedIndex(L"nvwgf2umx.dll", 13) == -1);
    // The log line: nothing when nothing was pinned, else the numbers and whether the module is still there.
    CHECK(DescribeNote("amdihk64.dll", 0, 0, 0, true).empty());
    const std::string line = DescribeNote("amdihk64.dll", 0x7FFE6FDE0000ull, 0x3C000, 1, true);
    CHECK(line == "driver helper amdihk64.dll: loaded by the graphics driver 1 time(s) and pinned "
                  "(base 0x00007FFE6FDE0000, size 0x3C000); still mapped");
    CHECK(DescribeNote("amdihk64.dll", 1, 2, 3, false).find("NOT mapped any more") != std::string::npos);
#if defined(_WIN32)
    larecomp::driver_pin::Install();
    larecomp::driver_pin::Install();  // twice is the same as once
    // Not on the list: loaded, freed, gone.
    const HMODULE other = LoadLibraryW(L"winmm.dll");
    CHECK(other != nullptr);
    if (other) {
        FreeLibrary(other);
        CHECK(GetModuleHandleW(L"winmm.dll") == nullptr);
    }
    // On the list: loaded, freed, still there.
    if (argc > 1) {
        const HMODULE helper = LoadLibraryA(argv[1]);
        CHECK(helper != nullptr);
        if (helper) {
            FreeLibrary(helper);
            const bool still = GetModuleHandleA("amdihk64.dll") != nullptr;
            std::printf("amdihk64.dll after FreeLibrary: %s\n", still ? "still mapped (pinned)" : "unmapped");
            CHECK(still);
            const std::string described = larecomp::driver_pin::Describe();
            std::printf("%s\n", described.c_str());
            CHECK(described.find("pinned") != std::string::npos && described.find("still mapped") != std::string::npos);
        }
    } else {
        std::printf("no amdihk64.dll path given: the pin itself was not tried\n");
    }
#else
    (void)argc;
    (void)argv;
#endif
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
