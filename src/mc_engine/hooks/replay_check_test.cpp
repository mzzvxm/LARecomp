// Unit test of replay_check_rules.h.
//   clang++ -std=c++23 -O2 -I src/mc_engine/hooks src/mc_engine/hooks/replay_check_test.cpp
// Exit code 0 = all passed.

#include "replay_check_rules.h"

#include <array>
#include <cstdio>
#include <map>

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

// The game's free-roam racers as far as a race's or a replay's start goes: a racer manager at 0x100 with a list at 0x200 of two
// racers a race takes off the road and one of another kind.
struct Racers {
    static constexpr uint32_t kA = 0x1000, kB = 0x2000, kOther = 0x3000;
    using Place = std::array<float, 3>;
    // Measured: where a racer is sent, and where one that was already off when a race started had come to rest.
    static constexpr Place kParkSpot{-510.0f, 9.5f, -400.0f}, kSettled{-510.1f, 8.3f, -400.0f};
    static constexpr Place kRoadA{-15.1f, -2.9f, -13.1f}, kRoadB{-9.8f, -2.9f, -7.9f};
    std::map<uint32_t, uint32_t> words{{0x104, 0x200}, {0x108, 3u << 16}, {0x200, kA}, {0x204, kB}, {0x208, kOther}};
    std::map<uint32_t, uint8_t> bytes{{kA + 872, 1}, {kB + 872, 1}, {kOther + 872, 0}, {kOther + 880, 1}};
    std::map<uint32_t, Place> place{{kA, kRoadA}, {kB, kRoadB}};
    std::map<uint32_t, Place> before;  // the places the last recording started from
    mc::replay_check::TakenRacers taken;

    bool Taken(uint32_t racer) { return bytes[racer + 880] != 0; }
    // What both starts do: the world's reset parks a taken racer again, the cars are put back where the recording started
    // from, and the racers not marked as taken are sent to the park spot.
    void Game(bool replay) {
        for (const uint32_t racer : {kA, kB})
            if (Taken(racer)) place[racer] = kParkSpot;
        for (const uint32_t racer : {kA, kB}) place[racer] = before[racer];
        const auto word = [&](uint32_t at) { return words[at]; };
        const auto byte = [&](uint32_t at) { return bytes[at]; };
        if (replay)
            taken.Restore(0x100, word, byte, [&](uint32_t at, uint8_t value) { bytes[at] = value; });
        else
            taken.Read(0x100, word, byte);
        for (const uint32_t racer : {kA, kB})
            if (!Taken(racer)) {
                bytes[racer + 880] = 1;
                place[racer] = kParkSpot;
            }
    }
    // Returns where the two racers are in the race's first update.
    std::map<uint32_t, Place> Race(bool first_update = true) {
        before = place;
        Game(false);
        if (first_update) taken.Keep();
        return place;
    }
    std::map<uint32_t, Place> Replay() {
        Game(true);
        return place;
    }
    // A car that has been parked for a while rests a little lower than where it was sent.
    void Settle() {
        for (const uint32_t racer : {kA, kB})
            if (place[racer] == kParkSpot) place[racer] = kSettled;
    }
    // Free roam gives a racer back to the road.
    void Free(uint32_t racer, const Place& at) {
        bytes[racer + 880] = 0;
        place[racer] = at;
    }
};

void CheckRacers() {
    Racers r;
    // One racer already off when the race starts, one free.
    r.bytes[Racers::kA + 880] = 1;
    r.place[Racers::kA] = Racers::kSettled;
    auto race = r.Race();
    Check(race[Racers::kA] == Racers::kSettled, "a racer parked before the race stays where it settled");
    Check(race[Racers::kB] == Racers::kParkSpot, "the race takes a free racer off the road");
    r.Settle();
    const auto before = r.before;
    r.taken.Read(0, [](uint32_t) -> uint32_t { return 0; }, [](uint32_t) -> uint8_t { return 0; });
    r.Game(false);  // the start the game makes on the way to showing the replay
    r.before = before;
    Check(r.Replay() == race, "the replay starts with both where the race had them");
    Check(r.Replay() == race, "and so does a second replay, also one started after a pause");
    Check(r.bytes[Racers::kOther + 880] == 1, "a racer a race does not take keeps its flag");

    // The race restarted, or quit and another started: both are parked now.
    r.Settle();
    race = r.Race();
    Check(race[Racers::kA] == Racers::kSettled && race[Racers::kB] == Racers::kSettled, "a second race finds both parked");
    Check(r.Replay() == race, "and its replay leaves both there");

    // Back on the road between races.
    r.Free(Racers::kA, Racers::kRoadA);
    r.Free(Racers::kB, Racers::kRoadB);
    race = r.Race();
    r.Settle();
    Check(r.Replay() == race && race[Racers::kA] == Racers::kParkSpot, "a later race takes them again, and so does its replay");

    // Seen in a first race: one racer was already off and at rest when it started, and the replay sent it to the park spot
    // again, which ended it in its first update.
    Racers first;
    first.bytes[Racers::kA + 880] = 1;
    first.place[Racers::kA] = Racers::kSettled;
    race = first.Race();
    Check(race[Racers::kA] == Racers::kSettled && first.Replay()[Racers::kA] == Racers::kSettled,
          "a racer at rest before the first race is not sent off again");

    // A replay with no record of its race, loaded in another session: the game's flags are left alone.
    Racers loaded;
    loaded.bytes[Racers::kA + 880] = 1;
    loaded.before = loaded.place;
    loaded.Replay();
    Check(loaded.Taken(Racers::kA) && loaded.place[Racers::kA] == Racers::kRoadA, "a replay without a record is left as the game does it");
}

}  // namespace

int main() {
    CheckRacers();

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
