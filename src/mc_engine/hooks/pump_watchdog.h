#pragma once
#include <cstdint>

namespace pump {
constexpr int64_t second = 1'000'000'000;

struct Watchdog {
    int64_t until = 0;
    int seconds = 0;

    bool Trip(int64_t now, int64_t last, int64_t early, bool playing, bool empty) {
        if (!playing || !empty || !last || now - last < 40'000'000 ||
            !early || early > now || now - early >= 2 * second || now < until) return false;
        // Count the quiet interval after recovery, so a ten-minute pause can repeat.
        seconds = !seconds || now - until >= 600 * second ? 60 :
                  seconds >= 300 ? 600 : seconds * 2;
        until = now + seconds * second;
        return true;
    }
};
}
