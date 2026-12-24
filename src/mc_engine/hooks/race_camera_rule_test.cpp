// When the race camera watch speaks and when it gives the camera back. Needs no game.
#include <cstdio>

#include "mc_engine/hooks/race_camera_rule.h"

using mc::race_camera::Action;
using mc::race_camera::Frame;
using mc::race_camera::Hud;
using mc::race_camera::Notes;
using mc::race_camera::RaceNotes;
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

// A race past the three second mark under the game's own camera.
Frame Driving(Hud hud) {
    Frame f = Stuck();
    f.scene_camera = false;
    f.hud = hud;
    return f;
}

struct Noted {
    int starts = 0;
    int hud_offs = 0;
};

Noted Note(RaceNotes& notes, const Frame& f, float seconds) {
    Noted noted;
    for (float t = 0.0f; t < seconds; t += f.dt) {
        const Notes n = notes.Look(f);
        noted.starts += n.start;
        noted.hud_offs += n.hud_off;
    }
    return noted;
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
        f.hud = Hud::kOn;
        ExpectNothing(f, "a menu camera with the HUD on is a healthy race");
        f.hud = Hud::kUnknown;
        ExpectNothing(f, "a menu camera with no HUD form to read");
        f.hud = Hud::kOff;
        const Seen seen = Run(f, 10.0f);
        Check(seen.reports == 1 && seen.give_backs == 0, "a menu camera with the HUD off is only reported");
        Check(Run(f, 2.9f).reports == 0, "a HUD off for under three seconds");
        f.paused = true;
        ExpectNothing(f, "paused under the menu camera");
    }
    {
        Frame f = Stuck();
        f.intro_scene = false;
        const Seen seen = Run(f, 10.0f);
        Check(seen.reports == 1 && seen.give_backs == 0, "another scene's stopped camera is only reported");
        f.clip_time = 0.0f;
        f.clip_length = 60.0f;
        Check(Run(f, 20.0f, true).reports == 0, "another scene still playing is left alone");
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
        const Seen first = Run(watch, stuck, 1.0f);
        Check(first.give_backs == 1, "and it then runs out");
        Run(watch, paused, 0.1f);
        const Seen again = Run(watch, stuck, 5.0f);
        Check(again.reports == 0 && again.give_backs == 0, "once per race, not once per pause");
        Frame restart = stuck;
        restart.race_ms = -3000;
        Run(watch, restart, 0.1f);
        const Seen next = Run(watch, stuck, 5.0f);
        Check(next.reports == 1 && next.give_backs == 1, "the next start is watched again");
    }
    {
        RaceNotes notes;
        const Noted noted = Note(notes, Driving(Hud::kOn), 10.0f);
        Check(noted.starts == 1 && noted.hud_offs == 0, "a normal race: one start line and nothing else");
        Frame restart = Driving(Hud::kOn);
        restart.race_ms = -3000;
        Check(Note(notes, restart, 1.0f).starts == 0, "nothing before GO");
        Check(Note(notes, Driving(Hud::kOn), 1.0f).starts == 1, "the next start gets its own line");
    }
    {
        RaceNotes notes;
        Check(Note(notes, Driving(Hud::kOff), 2.9f).hud_offs == 0, "a HUD off for under three seconds");
        Check(Note(notes, Driving(Hud::kOff), 10.0f).hud_offs == 1, "a HUD that stays off is noted once");
    }
    {
        RaceNotes notes;
        Note(notes, Driving(Hud::kOff), 2.0f);
        Frame paused = Driving(Hud::kOff);
        paused.paused = true;
        Check(Note(notes, paused, 10.0f).hud_offs == 0, "paused");
        Check(Note(notes, Driving(Hud::kOff), 2.0f).hud_offs == 0, "a pause starts the wait again");
        Frame scene = Driving(Hud::kOff);
        scene.scene_camera = true;
        Check(Note(notes, scene, 10.0f).hud_offs == 0, "a cutscene hides the HUD itself");
        Check(Note(notes, Driving(Hud::kUnknown), 10.0f).hud_offs == 0, "no HUD form to read");
    }
    std::printf(failures ? "%d failures\n" : "race_camera_rule: all checks passed\n", failures);
    return failures ? 1 : 0;
}
