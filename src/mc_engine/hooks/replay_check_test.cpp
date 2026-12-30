// Unit test of replay_check_rules.h.
//   clang++ -std=c++23 -O2 -I src/mc_engine/hooks src/mc_engine/hooks/replay_check_test.cpp
// Exit code 0 = all passed.

#include "replay_check_rules.h"

#include <cstdio>

namespace {

using mc::replay_check::Record;
using mc::replay_check::Update;

int g_failed = 0;

void Check(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok" : "FAILED", what);
    if (!ok) ++g_failed;
}

Update At(int i) {
    Update u;
    u.step = 0x3C888889;
    u.scale = 0x3F800000;
    u.race_ms = -3000 + 16 * i;
    u.cars = {{0, {static_cast<uint32_t>(i), 2, 3}}, {4, {5, 6, static_cast<uint32_t>(i)}}};
    return u;
}

bool Has(const std::optional<std::string>& text, const char* part) {
    return text && text->find(part) != std::string::npos;
}

}  // namespace

namespace {

// The update in which the flight starts: the wait of states 21 to 26, over the recorded steps, from what the timer held.
int FlightStart(float timer, const float* steps, int count) {
    for (int i = 0; i < count; ++i) {
        if (timer + steps[i] + 0.0001f >= 0.1f) return i;
        timer += steps[i];
    }
    return count;
}

}  // namespace

int main() {
    // Measured steps at an uncapped frame rate; the update before the recording took 4.1 ms in the race and 17.2 ms in its replay.
    constexpr float kSteps[] = {0.0333f, 0.0144f, 0.0059f, 0.0166f, 0.0143f, 0.0059f, 0.0164f, 0.0143f, 0.0065f, 0.0161f};
    constexpr float kRaceTimer = 0.0041f, kReplayTimer = 0.0172f;
    Check(FlightStart(kRaceTimer, kSteps, 10) != FlightStart(kReplayTimer, kSteps, 10), "the unrecorded step alone moves the flight");
    Check(FlightStart(mc::replay_check::WarpTimerAtStart(26, kRaceTimer), kSteps, 10) ==
              FlightStart(mc::replay_check::WarpTimerAtStart(26, kReplayTimer), kSteps, 10),
          "with the timer started with the recording, the race's and the replay's flight start in one update");
    Check(mc::replay_check::WarpTimerAtStart(19, 1.5f) == 1.5f && mc::replay_check::WarpTimerAtStart(29, 1.5f) == 1.5f,
          "a flight already running and an idle warper keep their timer");

    Record race;
    for (int i = 0; i < 100; ++i) race.Add(At(i));
    for (int i = 0; i < 100; ++i) race.Compare(At(i), 0);
    Check(!race.found().cars && !race.found().time, "the same updates have no difference");

    race.Restart();
    for (int i = 0; i < 100; ++i) {
        Update u = At(i);
        if (i < 2) u.race_ms = 12345;
        if (i >= 40) u.race_ms += 1;
        if (i >= 60) u.cars[1].pos[1] = 7;
        race.Compare(u, 0);
    }
    Check(Has(race.found().time, "update 40: the race clock"), "the first time difference, after the two updates that may differ");
    Check(Has(race.found().cars, "update 60: car 4 was elsewhere, now at 0.000000"), "the first car difference, with the car and where it is now");
    Check(race.found().car_slot == 4u, "and its slot, for the lines that name the car");

    race.Restart();
    Check(!race.found().cars && race.compared() == 0, "a restarted replay starts over");
    Update fewer = At(0);
    fewer.cars.pop_back();
    race.Compare(fewer, 0);
    Check(Has(race.found().cars, "there were 2 cars, now 1"), "a car that is missing");

    race.Clear();
    Check(!race.CorrectedHandling(), "a saved race without a local record uses original handling");
    race.NoteQuickSteer();  // nothing is being recorded yet
    race.Add(At(0));
    auto corrected = At(1);
    corrected.corrected_handling = true;
    race.Add(corrected);
    race.NoteQuickSteer();
    race.Add(At(2));
    Check(!race.QuickSteer(), "no update of the replay has started");
    bool steer[3];
    for (int i = 0; i < 3; ++i) {
        race.Compare(At(i), 0);
        steer[i] = race.QuickSteer();
        Check(race.CorrectedHandling() == (i == 1), "the recorded handling follows the update");
    }
    Check(!steer[0] && steer[1] && !steer[2], "the replay takes the quick rate in the updates the race did");
    race.Compare(At(3), 0);
    Check(!race.QuickSteer(), "and in none past the record");

    race.Restart();
    race.Compare(At(0), 0);
    race.Compare(At(1), 1);  // the record's bit of this update is 0
    Check(!race.CorrectedHandling(), "another race keeps original handling");
    Check(race.other_race() && !race.QuickSteer() && !race.found().cars, "a replay of another race is not compared or steered");
    race.Restart();
    race.SetBit(1);  // the last update recorded
    for (int i = 0; i < 3; ++i) race.Compare(At(i), i == 2 ? 1 : 0);
    Check(!race.other_race(), "the bits of the race itself");

    race.Clear();
    race.Compare(At(0), 0);
    Check(race.empty() && !race.found().cars, "without a record nothing is claimed");

    std::printf("%s\n", g_failed ? "FAILED" : "all passed");
    return g_failed ? 1 : 0;
}
