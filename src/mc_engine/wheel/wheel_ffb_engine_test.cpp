// Force feedback's engine (wheel_ffb.cpp) on a made-up wheel, whose force goes to the log and no device. io_test/
// stands in for the settings and the log. Exit 0 = passed.

#include "wheel_ffb.h"

#include "larecomp_log.h"
#include "settings/larecomp_settings.h"

#include <cstdio>
#include <string>

using namespace larecomp::wheel::ffb;
namespace settings = larecomp::settings;

namespace {

int g_failed = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_failed;                                                \
        }                                                              \
    } while (0)

Clock::time_point g_now = Clock::now();
uint64_t g_frame = 0;

void Run(int ms) {
    for (int t = 0; t < ms; t += 4) {
        g_now += std::chrono::milliseconds(4);
        TickIn in{};
        in.now = g_now;
        in.focused = true;
        in.driving = true;
        in.frame = ++g_frame;
        in.speed_ms = 20.0f;
        Tick(in);
    }
}

int Count(const char* part) {
    int n = 0;
    for (const std::string& line : wheel_io_test::Said()) n += line.find(part) != std::string::npos;
    return n;
}

// wheel_ffb_sign changed while the wheel is armed is taken at once, each time and only once.
void SignTakenLive() {
    DeviceOpened(true, 0, 0);
    Run(200);
    CHECK(Count("ffb armed") == 1 && Count("wheel_ffb_sign is now") == 0);
    int armed = 1, changes = 0;
    for (const char* mode : {"inverted", "normal", "auto", "inverted"}) {
        settings::wheel_ffb_sign.Set(mode);
        Run(200);
        CHECK(Count("wheel_ffb_sign is now") == ++changes);
        CHECK(Count("ffb armed") == ++armed);
    }
    Run(500);
    CHECK(Count("wheel_ffb_sign is now") == changes && Count("ffb armed") == armed);
    DeviceClosing();
}

}  // namespace

int main() {
    SignTakenLive();
    if (g_failed) {
        std::printf("%d check(s) failed\n", g_failed);
        return 1;
    }
    std::printf("wheel_ffb_engine_test: passed\n");
    return 0;
}
