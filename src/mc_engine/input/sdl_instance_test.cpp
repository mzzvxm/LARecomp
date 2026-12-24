// A check that needs no game: which SDL the exe's own SDL code talks to (sdl_instance.h): the one-SDL
// predicate, the wheel thread's two gates (wait for the SDK's gamepad layer, announce the pads present at
// launch), and that the game leaves SDL_GAMECONTROLLER_IGNORE_DEVICES alone.
// Build: cmake --build <build dir> --target larecomp_sdl_instance_test, then run it; exit 0 = passed.
// What it cannot show: SDL itself with a wheel connected.

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "mc_engine/input/sdl_instance.h"

using namespace larecomp::sdlinst;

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

// The four situations the predicate has to tell apart.
void TestOneSdl() {
    // 0.10 on Windows: the SDK's pad driver is SDL (the default), but it is the DLL's copy: NOT one SDL.
    CHECK(!OneSdl(false, "sdl"));
    // 0.11 and Linux: the driver is SDL and the exe calls the very same one.
    CHECK(OneSdl(true, "sdl"));
    // A driver that is not SDL (a larecomp.toml from Windows says xinput): never one SDL for the pad code.
    CHECK(!OneSdl(true, "xinput"));
    CHECK(!OneSdl(false, "xinput"));
    CHECK(!OneSdl(true, ""));
    CHECK(!OneSdl(true, "SDL"));  // the flag is compared as it is stored
    // The compile-time default follows the platform and the build's switch, nothing else.
#if defined(LARECOMP_SHARED_SDL)
    static_assert(kExeSdlIsSdks, "the 0.11 line shares SDL");
#elif defined(_WIN32)
    static_assert(!kExeSdlIsSdks, "0.10 on Windows has two SDLs");
#else
    static_assert(kExeSdlIsSdks, "Linux keeps the one-SDL assumption");
#endif
    CHECK(OneSdl("sdl") == kExeSdlIsSdks);
    CHECK(!OneSdl("xinput"));
    static_assert(OneSdl(true, "sdl") && !OneSdl(false, "sdl"), "the predicate is a constant expression");
}

// The bug: on 0.10 Windows the wheel thread waited for a gamepad layer that only a dialog starts.
void TestGate() {
    // Two SDLs: never wait, whether or not the exe's own gamepad layer is up.
    CHECK(!MustWaitForSdkGamepadLayer(false, false));
    CHECK(!MustWaitForSdkGamepadLayer(false, true));
    // One SDL: wait until the SDK's driver has started the gamepad layer, then go.
    CHECK(MustWaitForSdkGamepadLayer(true, false));
    CHECK(!MustWaitForSdkGamepadLayer(true, true));
}

void TestAnnounce() {
    // Two SDLs: never due, not even with the layer reported up for a minute.
    {
        PadAnnounceTimer t(false);
        CHECK(t.Finished());
        for (int64_t ms = 0; ms < 60000; ms += 100) CHECK(!t.Due(true, ms));
    }
    // One SDL: not due while the SDK's gamepad layer is down.
    {
        PadAnnounceTimer t(true);
        CHECK(!t.Finished());
        for (int64_t ms = 0; ms < 10000; ms += 100) CHECK(!t.Due(false, ms));
        CHECK(!t.Finished());
        // The delay counts from the first pass that saw the layer up (10000 here), not from the start.
        CHECK(!t.Due(true, 10000));
        CHECK(!t.Due(true, 12999));
        CHECK(t.Due(true, 13000));
        // Once: never again.
        CHECK(t.Finished());
        CHECK(!t.Due(true, 13001));
        CHECK(!t.Due(true, 60000));
    }
    // The layer dropping out and coming back does not restart the delay (the first sighting stays).
    {
        PadAnnounceTimer t(true, 1000);
        CHECK(!t.Due(true, 500));
        CHECK(!t.Due(false, 900));
        CHECK(t.Due(true, 1500));
        CHECK(!t.Due(true, 1600));
    }
    // A custom delay.
    {
        PadAnnounceTimer t(true, 0);
        CHECK(t.Due(true, 42));
    }
}

// SDL drops a device named in SDL_GAMECONTROLLER_IGNORE_DEVICES from the joystick list too, so a game that
// lists wheels there never finds them. SDL offers no way to ask that rule without the device itself (a
// virtual joystick is not filtered), so what is checked is that no source of the game names the variable
// except the one that reports its value in the log.
void TestNobodyWritesTheIgnoreList() {
    namespace fs = std::filesystem;
    int files = 0;
    std::vector<std::string> writers;
    for (const auto& entry : fs::recursive_directory_iterator(fs::path(LARECOMP_SOURCE_DIR) / "src")) {
        const std::string ext = entry.path().extension().string();
        const std::string name = entry.path().filename().string();
        if (!entry.is_regular_file() || (ext != ".cpp" && ext != ".h") || name.find("_test.cpp") != std::string::npos) {
            continue;
        }
        ++files;
        std::ifstream in(entry.path());
        for (std::string line; std::getline(in, line);) {
            const size_t first = line.find_first_not_of(" \t");
            if (first != std::string::npos && line.compare(first, 2, "//") == 0) continue;
            const bool named = line.find("\"SDL_GAMECONTROLLER_IGNORE_DEVICES\"") != std::string::npos ||
                               line.find("SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES") != std::string::npos;
            if (named && !(name == "own_sdl.h" && line.find("hint(") != std::string::npos)) {
                writers.push_back(name + ": " + line);
            }
        }
    }
    CHECK(files > 100);
    for (const std::string& w : writers) std::printf("  names the ignore list: %s\n", w.c_str());
    CHECK(writers.empty());
}

}  // namespace

int main() {
    TestOneSdl();
    TestGate();
    TestAnnounce();
    TestNobodyWritesTheIgnoreList();
    if (g_failed != 0) {
        std::printf("sdl_instance_test: %d of %d checks FAILED\n", g_failed, g_checks);
        return 1;
    }
    std::printf("sdl_instance_test: %d checks passed\n", g_checks);
    return 0;
}
