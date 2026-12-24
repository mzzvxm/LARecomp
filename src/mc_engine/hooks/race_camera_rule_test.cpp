// When the race camera watch speaks and when it gives the camera back. Needs no game.
#include <cstdio>

#include "mc_engine/hooks/race_camera_rule.h"

using mc::race_camera::Action;
using mc::race_camera::Frame;
using mc::race_camera::Watch;

namespace {

int failures = 0;

void Check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s\n", what);
    ++failures;
}

constexpr float kStep = 1.0f / 60.0f;

// A race past GO with the intro's camera stuck, its clock standing still.
Frame Stuck() {
    Frame f;
    f.dt = kStep;
    f.race_running = true;
    f.race_ms = 4000;
    f.scene_camera = true;
    f.intro_scene = true;
    f.clip_time = 5.0f;
    f.clip_length = 7.3f;
    return f;
}

struct Seen {
    int reports = 0;
    int give_backs = 0;
    float first_give_back = -1.0f;
};

// Runs `seconds` of frames; with `playing`, the clip's clock advances.
Seen Run(Watch& watch, Frame f, float seconds, bool playing = false) {
    Seen seen;
    for (float t = 0.0f; t < seconds; t += f.dt) {
        const Action a = watch.Look(f);
        seen.reports += a.report;
        if (a.give_back) {
            ++seen.give_backs;
            seen.first_give_back = t;
        }
        if (playing) f.clip_time += f.dt;
    }
    return seen;
}

Seen Run(const Frame& f, float seconds, bool playing = false) {
    Watch watch;
    return Run(watch, f, seconds, playing);
}

void ExpectNothing(const Frame& f, const char* what) {
    const Seen seen = Run(f, 10.0f);
    Check(seen.reports == 0 && seen.give_backs == 0, what);
}

}  // namespace

int main() {
    {
        const Seen seen = Run(Stuck(), 10.0f);
        Check(seen.reports == 1, "a stuck intro camera is reported once");
        Check(seen.give_backs == 1, "a stuck intro camera is given back once");
        Check(seen.first_give_back > 0.9f && seen.first_give_back < 1.2f, "it is given back after a second");
    }
    {
        Frame f = Stuck();
        f.clip_time = 7.3f;
        Check(Run(f, 2.0f).give_backs == 1, "a finished clip is given back");
    }
    {
        Frame f = Stuck();
        f.clip_time = 0.0f;
        f.clip_length = 60.0f;
        const Seen seen = Run(f, 20.0f, true);
        Check(seen.reports == 1 && seen.give_backs == 0, "a scene still playing is only reported");
    }
    {
        Frame f = Stuck();
        f.scene_camera = false;
        f.menu_camera = true;
        const Seen seen = Run(f, 10.0f);
        Check(seen.reports == 1 && seen.give_backs == 0, "a menu camera is only reported");
    }
    {
        Frame f = Stuck();
        f.intro_scene = false;
        const Seen seen = Run(f, 10.0f);
        Check(seen.reports == 1 && seen.give_backs == 0, "another scene's camera is only reported");
    }
    {
        Frame f = Stuck();
        f.race_running = false;
        ExpectNothing(f, "no race");
        f = Stuck();
        f.race_ms = 2999;
        ExpectNothing(f, "before three seconds of race");
        f = Stuck();
        f.race_ms = -5000;
        ExpectNothing(f, "before GO");
        f = Stuck();
        f.paused = true;
        ExpectNothing(f, "paused");
        f = Stuck();
        f.photo = true;
        ExpectNothing(f, "photo mode");
        f = Stuck();
        f.replay = true;
        ExpectNothing(f, "replay");
        f = Stuck();
        f.online = true;
        ExpectNothing(f, "online");
        f = Stuck();
        f.own_camera = true;
        ExpectNothing(f, "the port's own camera");
        f = Stuck();
        f.scene_camera = false;
        ExpectNothing(f, "the game's camera");
    }
    {
        Watch watch;
        const Frame stuck = Stuck();
        Frame paused = stuck;
        paused.paused = true;
        Run(watch, stuck, 0.8f);
        Run(watch, paused, 0.1f);
        Check(Run(watch, stuck, 0.8f).give_backs == 0, "a pause starts the wait again");
        Check(Run(watch, stuck, 1.0f).give_backs == 1, "and it then runs out");
        Frame game = stuck;
        game.scene_camera = false;
        Run(watch, game, 0.1f);
        Check(Run(watch, stuck, 2.0f).give_backs == 1, "a second occurrence is handled again");
    }
    std::printf(failures ? "%d failures\n" : "race_camera_rule: all checks passed\n", failures);
    return failures ? 1 : 0;
}
