// Unit test of transition_time.h.
//   clang++ -std=c++23 -O2 -I src/mc_engine/hooks src/mc_engine/hooks/transition_time_test.cpp
// Exit code 0 = all passed.

#include "transition_time.h"

#include <cmath>
#include <cstdio>
#include <set>

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok) ++g_failed;
}

// What the game does: whole updates of the current one's length.
float GameRounds(float seconds, float step) {
    const float fps = 1.0f / step;
    const float updates = seconds * fps;
    return std::trunc(updates + 0.5f) / fps;
}

}  // namespace

int main() {
    using mc::ui::WholeConsoleUpdates;

    // The fault: one length, set in updates of 14 to 21 ms, comes out differently.
    std::set<float> game, ours;
    for (int ms = 14; ms <= 21; ++ms) {
        game.insert(GameRounds(3.02f, ms / 1000.0f));
        ours.insert(WholeConsoleUpdates(3.02f));
    }
    Check(game.size() > 2, "the game's rounding depends on the update's length");
    Check(ours.size() == 1, "ours does not");

    // At the console's rate both give the same, so the lengths are the console's.
    bool same = true;
    for (int i = 0; i <= 2000; ++i) {
        const float seconds = i / 200.0f;
        same = same && WholeConsoleUpdates(seconds) == GameRounds(seconds, 1.0f / 30.0f);
    }
    Check(same, "what the console got, from 0 to 10 s");
    Check(WholeConsoleUpdates(0.0f) == 0.0f, "nothing stays nothing");
    Check(std::fabs(WholeConsoleUpdates(3.75f) - 112.0f / 30.0f) < 1e-5f, "a camera flight's 3.75 s, as measured in the game at 30 FPS");

    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
}
