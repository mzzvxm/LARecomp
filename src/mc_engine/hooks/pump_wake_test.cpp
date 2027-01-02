#include "pump_watchdog.h"
#include <cstdio>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "failed line %d\n", __LINE__); return 1; } } while (0)

int main() {
    pump::Watchdog guard;
    int64_t now = 4 * pump::second;
    auto gap = [&](bool active, bool empty) {
        return guard.Trip(now, now - 40'000'000, now - 1, active, empty);
    };
    CHECK(!gap(false, true));
    CHECK(!gap(true, false));
    CHECK(!guard.Trip(now, now - 1, now - 1, true, true));
    CHECK(!guard.Trip(now, now - pump::second, now - 2 * pump::second, true, true));
    const int penalties[] = {60, 120, 240, 480, 600, 600};
    for (int seconds : penalties) {
        CHECK(gap(true, true));
        CHECK(guard.until == now + seconds * pump::second);
        now = guard.until - 1;
        CHECK(!gap(true, true));
        ++now;
    }
    now += 600 * pump::second;
    CHECK(gap(true, true) && guard.seconds == 60);
}
