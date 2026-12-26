#pragma once
// When a race has been running for a few seconds, a cutscene camera that has stopped, or a
// menu camera with the HUD off, means something did not hand the camera back. A menu camera
// with the HUD on is not one: it follows the car in some healthy races. This is the decision alone:
// what to log and when to give the camera back (hooks/race_camera.cpp reads the game).

namespace mc::race_camera {

// The race clock reads 0 at GO; every race intro has handed the camera back by then.
inline constexpr int kRaceMs = 3000;
// How long the wrong camera has to stay, so that a single odd frame does nothing.
inline constexpr float kWrongSeconds = 1.0f;
// How long a scene camera's clock has to stand still to count as stopped.
inline constexpr float kStillSeconds = 1.0f;

// Whether the game's HUD form is shown.
enum class Hud { kUnknown, kOff, kOn };

struct Frame {
    float dt = 0.0f;          // seconds since the last look
    bool race_running = false;
    int race_ms = 0;          // the race clock, negative before GO
    bool paused = false;
    bool photo = false;
    bool replay = false;
    bool online = false;
    bool own_camera = false;  // one of this port's cameras drives the picture
    bool menu_camera = false;      // a map, warp or other menu camera
    bool scene_camera = false;     // the cutscene director's camera
    bool intro_scene = false;      // that camera was installed by a race start scene
    float clip_time = 0.0f;        // the scene camera's clock and the clip's length
    float clip_length = 0.0f;
    Hud hud = Hud::kUnknown;
};

struct Action {
    bool report = false;     // log what is holding the camera, once
    bool give_back = false;  // end the intro's camera and ask for the game's, once
};

// The plain lines in the log about a race, whatever the camera does: one at the three second
// mark of every start, and one if the HUD then stays off for three seconds while the game's
// driving camera has the picture. Nothing is changed by these.
inline constexpr float kHudOffSeconds = 3.0f;

struct Notes {
    bool start = false;
    bool hud_off = false;
};

class RaceNotes {
public:
    Notes Look(const Frame& f) {
        if (!f.race_running || f.race_ms < kRaceMs) {
            *this = RaceNotes{};
            return {};
        }
        Notes notes;
        if (!started_) started_ = notes.start = true;
        const bool driving = !f.menu_camera && !f.scene_camera && !f.own_camera && !f.paused && !f.photo && !f.replay;
        off_ = driving && f.hud == Hud::kOff ? off_ + f.dt : 0.0f;
        if (!said_off_ && off_ >= kHudOffSeconds) said_off_ = notes.hud_off = true;
        return notes;
    }

private:
    float off_ = 0.0f;
    bool started_ = false;
    bool said_off_ = false;
};

// Each kind is reported once per race, and the camera given back once.
class Watch {
public:
    Action Look(const Frame& f) {
        if (!f.race_running || f.race_ms < kRaceMs) {
            *this = Watch{};
            return {};
        }
        const bool due = !f.paused && !f.photo && !f.replay && !f.online && !f.own_camera;
        const bool scene = due && f.scene_camera;
        const bool menu = due && !f.scene_camera && f.menu_camera && f.hud == Hud::kOff;

        still_ = scene && seen_clock_ && f.clip_time == clock_ ? still_ + f.dt : 0.0f;
        clock_ = f.clip_time;
        seen_clock_ = scene;
        scene_ = scene ? scene_ + f.dt : 0.0f;
        menu_ = menu ? menu_ + f.dt : 0.0f;

        Action action;
        if (menu_ >= kHudOffSeconds && !menu_reported_) menu_reported_ = action.report = true;
        if (scene_ < kWrongSeconds) return action;
        const bool over = f.clip_length > 0.0f && f.clip_time >= f.clip_length;
        const bool stopped = over || still_ >= kStillSeconds;
        // Another scene that is still playing may be the game's own, mid race.
        if (!scene_reported_ && (f.intro_scene || stopped)) scene_reported_ = action.report = true;
        // A clip that is still playing is a longer scene, not a stuck one.
        if (!given_back_ && f.intro_scene && stopped) given_back_ = action.give_back = true;
        return action;
    }

private:
    float scene_ = 0.0f;
    float menu_ = 0.0f;
    float still_ = 0.0f;
    float clock_ = 0.0f;
    bool seen_clock_ = false;
    bool scene_reported_ = false;
    bool menu_reported_ = false;
    bool given_back_ = false;
};

}  // namespace mc::race_camera
