// What a warp's loading wait is held by and when the log says so. Needs no game.
#include <cstdio>
#include <initializer_list>

#include "mc_engine/hooks/warper_wait.h"

using mc::warper_wait::Blocker;
using mc::warper_wait::Frame;
using mc::warper_wait::Holding;
using mc::warper_wait::Say;
using mc::warper_wait::Watch;
using mc::warper_wait::WayOut;

namespace {

int failures = 0;

void Check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s\n", what);
    ++failures;
}

// The wait before a race: the camera has arrived, the script has not answered yet.
Frame Waiting() {
    Frame f;
    f.dt = 1.0f / 30.0f;
    f.state = 4;
    f.first_move_done = true;
    f.gps_hold = true;
    return f;
}

struct Seen {
    int stuck = 0;
    int went_on = 0;
    float said_at = -1.0f;
    int taken = 0;
    float taken_at = -1.0f;
    float held = -1.0f;
    WayOut way = WayOut::kNone;
    Blocker blocker = Blocker::kNone;
};

void Run(Watch& watch, const Frame& f, float seconds, Seen& seen) {
    for (float t = 0.0f; t < seconds; t += f.dt) {
        const Say say = watch.Look(f);
        seen.went_on += say.went_on;
        if (say.take != WayOut::kNone) {
            ++seen.taken;
            seen.taken_at = say.held;
            seen.way = say.take;
        }
        if (say.stuck) {
            ++seen.stuck;
            seen.said_at = say.seconds;
            seen.held = say.held;
            seen.blocker = say.blocker;
        }
    }
}

}  // namespace

int main() {
    Frame f = Waiting();
    Check(Holding(f) == Blocker::kScene, "a scene the script never readies");
    f.first_move_done = false;
    Check(Holding(f) == Blocker::kFirstMove, "the first move comes before the scene");
    f = Waiting();
    f.time_scale = 0.999f;
    Check(Holding(f) == Blocker::kTimeWarp, "the time scale");
    f = Waiting();
    f.saving = true;
    Check(Holding(f) == Blocker::kSaving, "a running save");
    f = Waiting();
    f.save_ok = false;
    Check(Holding(f) == Blocker::kSaveFailed, "a failed save");
    f.scene_ready = true;
    f.gps_hold = false;
    Check(Holding(f) == Blocker::kOther, "a ready scene that is not held skips the save checks");
    f.gps_hold = true;
    Check(Holding(f) == Blocker::kSaveFailed, "a held scene does not skip them");
    f = Waiting();
    f.state = 11;
    Check(Holding(f) == Blocker::kOther, "state 11 does not wait for a scene");
    f.speech_pending = true;
    Check(Holding(f) == Blocker::kSpeech, "state 11 waits for the voice lines");
    f.save_ok = false;
    Check(Holding(f) == Blocker::kSpeech, "before it looks at the save");
    f = Waiting();
    f.state = 17;
    Check(Holding(f) == Blocker::kOther, "state 17 does not wait for a scene");
    f.fading = true;
    Check(Holding(f) == Blocker::kCutscene, "state 17 after its fade");
    f.state = 14;
    Check(Holding(f) == Blocker::kOther, "state 14 waits for the city only");
    f.state = 20;
    Check(Holding(f) == Blocker::kNone, "a flight is not a loading wait");

    Frame gone = Waiting();
    gone.state = 26;
    {
        Watch watch;
        Seen seen;
        Run(watch, Waiting(), 9.0f, seen);
        Run(watch, gone, 30.0f, seen);
        Check(seen.stuck == 0 && seen.went_on == 0, "a healthy wait says nothing");
    }
    {
        Watch watch;
        Seen seen;
        Run(watch, Waiting(), 59.0f, seen);
        Check(seen.stuck == 1 && seen.blocker == Blocker::kScene, "a hang is named once");
        Check(seen.said_at >= 10.0f && seen.said_at < 10.1f, "at ten seconds");
        Run(watch, Waiting(), 2.0f, seen);
        Check(seen.stuck == 2 && seen.held >= 60.0f && seen.held < 60.1f, "a scene still not ready is named again at a minute");
        Run(watch, Waiting(), 200.0f, seen);
        Check(seen.stuck == 2, "and not after that");
        Check(seen.taken == 0, "there is no way out of a scene that is never ready");
        Frame saving = Waiting();
        saving.saving = true;
        Run(watch, saving, 5.0f, seen);
        Check(seen.stuck == 3 && seen.blocker == Blocker::kSaving && seen.held < 0.1f, "a new blocker is named with its own time");
        Run(watch, gone, 5.0f, seen);
        Check(seen.went_on == 1, "and once when it goes on");
    }
    {
        Frame saving = Waiting(), failed = Waiting();
        saving.saving = true;
        failed.save_ok = false;
        for (const Frame& save : {saving, failed}) {
            Watch watch;
            Seen seen;
            Run(watch, save, 600.0f, seen);
            Check(seen.stuck == 1 && seen.taken == 0, "a save is named and waited for however long it takes");
        }
    }
    const struct {
        const char* name;
        Frame frame;
        WayOut way;
    } outs[] = {
        {"first move", [] { Frame w = Waiting(); w.first_move_done = false; return w; }(), WayOut::kFinishFirstMove},
        {"time scale", [] { Frame w = Waiting(); w.time_scale = 0.5f; return w; }(), WayOut::kResetTimeScale},
    };
    for (const auto& out : outs) {
        Watch watch;
        Seen seen;
        Run(watch, out.frame, 29.0f, seen);
        Check(seen.taken == 0, out.name);
        Run(watch, out.frame, 60.0f, seen);
        Check(seen.taken == 1 && seen.way == out.way, out.name);
        Check(seen.taken_at >= 30.0f && seen.taken_at < 30.1f, out.name);
    }
    for (const auto& out : outs) {
        // The blocker starts late in the state: its thirty seconds start with it.
        Watch watch;
        Seen seen;
        Run(watch, Waiting(), 29.0f, seen);
        Run(watch, out.frame, 29.0f, seen);
        Check(seen.taken == 0, "a late blocker gets its whole time");
        Run(watch, out.frame, 2.0f, seen);
        Check(seen.taken == 1, "and then its way out");
    }
    for (const auto& out : outs) {
        Watch watch;
        Seen seen;
        Run(watch, out.frame, 20.0f, seen);
        Frame paused = out.frame;
        paused.paused = true;
        Run(watch, paused, 300.0f, seen);
        Check(seen.taken == 0, "a paused game does not run the clock down");
        Run(watch, out.frame, 9.0f, seen);
        Check(seen.taken == 0, "nor does the pause count afterwards");
        Run(watch, out.frame, 2.0f, seen);
        Check(seen.taken == 1, "the clock goes on from where it stopped");
    }
    {
        Watch watch;
        Seen seen;
        Frame late = Waiting();
        late.first_move_done = false;
        Run(watch, late, 30.5f, seen);
        Frame finishing = Waiting();
        finishing.scene_ready = true;
        finishing.gps_hold = false;
        Run(watch, finishing, 1.0f, seen);
        Check(seen.stuck == 1, "finishing after a way out is not named");
        Run(watch, finishing, 20.0f, seen);
        Check(seen.stuck == 2 && seen.blocker == Blocker::kOther, "but a wait that goes on lasting is");
    }
    if (failures == 0) std::printf("warper_wait: all passed\n");
    return failures == 0 ? 0 : 1;
}
