#pragma once
//
// The scene runner: arms a scene file, keeps it loaded (hot reload by time stamp), owns
// scene time, and applies the world tracks to the game: hour and weather through the time-of-day hooks, the ambient
// switches through the game's own script natives, the time scale through the engine timer, settings through the cvars.
// The parser, the timeline and the clock are in scene.h; this file is the glue.
//
// Nothing runs unless a scene is armed. A scene is armed by the cvar mcla_scene (a path; empty = off) or, in the test
// harness, by the tour command `scene <file>` that sets it. The camera, HUD and car tracks have no applier here: the packages
// that own them register one (RegisterTrackApplier) and get the scene and its time every update.
//

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "scene.h"
#include "scene_capture_resets.h"

namespace mc::cinematic {

// Once per game update on the game thread (Patch_DeltaTimePre). One string test when no scene is armed.
void TickScene();

// Request a scene file on the game thread. A held load starts at zero with the world still updating.
void SceneRequestFile(const std::string& path, bool hold_at_start, bool capture_warmup);
bool PrepareDirectorSceneCapture(std::optional<bool> streamed = std::nullopt);
SceneCaptureResets ConsumeSceneCaptureResets();

// Where the runner is. kPending: armed, the file not read yet. kWaiting: read, waiting for a car on the road. kRunning:
// scene time moves. kFinished: reached its `end` and handed everything back. kFailed: the file is missing or has an error and
// no earlier version is loaded.
enum class SceneState : uint8_t { kOff, kPending, kWaiting, kRunning, kFinished, kFailed };
SceneState CurrentSceneState();
const char* SceneStateName(SceneState state);

// True when a scene was armed and has finished or failed: what a tour's `scene_wait` waits for.
bool SceneDone();

// Scene time in seconds while running (the last time it reached when finished), else 0.
double SceneTime();

// The armed scene's file, as it was looked up (a full path when one was found), and its name from the `scene` line; empty when none is armed or
// the file has not been read. A take copies the file into its folder (capture_mode.cpp). A file a scene names (a car's route) is looked for
// beside it. Game thread only (the appliers' begin / apply / end).
std::string SceneFilePath();
std::string SceneName();

// The game's state as the take's state log writes it (take_folder.h StateRow): the engine timer's two deltas and its time scale word, the
// day cycle's hour, the pause flag, and the player's car (the live matrix, 16 floats, read the way map_warp.cpp reads it). Game thread only,
// between updates (the hand-over of a frame). False when the runtime is not up; a field it cannot read stays 0.
struct GameStateSample {
    float hour = 0.0f;
    float time_scale = 0.0f;
    float dt = 0.0f;           // seconds: this update's step after the time scale
    float dt_unscaled = 0.0f;  // before it
    bool paused = false;
    bool world_ready = false;  // a car on the road and the ambient manager built
    uint32_t player = 0;       // the player's racer (guest address), 0 = none
    bool has_matrix = false;
    float matrix[16] = {};     // the player car's live matrix: right, up, back, position rows
};
bool SampleGameState(GameStateSample* out);

// What the other packages' tracks implement. The runner calls begin when a scene starts (and again when a reload restarts it),
// apply with the scene time on every game update while it runs, and end when it finishes, is replaced or is turned off:
// whatever the applier changed in the game goes back there. `tracks` lists the tracks it takes over (a bit per Track), so the
// log can say which keys of a scene nobody applies.
struct TrackApplier {
    const char* name;  // for the log: "camera", "hud", "cars"
    uint32_t tracks;   // 1u << static_cast<int>(Track::kCamera) | ...
    void (*begin)(const Scene& scene);
    void (*apply)(const Scene& scene, double t);
    void (*end)();
    // Optional (the Director's soft reload): the scene file changed while the scene runs at time `t`; the clock and the
    // game are kept. Re-read the keys from `scene` and keep what is running (the cars make again only a car whose statement changed). An applier with none is
    // ended and begun again with the new scene, as a restart did.
    void (*reload)(const Scene& scene, double t) = nullptr;
};
constexpr uint32_t TrackBit(Track t) {
    return 1u << static_cast<int>(t);
}
// Up to eight (camera, capture, cars and hud use four); the appliers are not owned (give it something that lives as long as the game).
bool RegisterTrackApplier(const TrackApplier* applier);

// ---------------------------------------------------------------------------------------------------------------- the Director's handles
//
// What src/mc_engine/cinematic/director uses to run the scene as a transport. Game thread only (Director::Tick runs after
// TickScene), and nothing here changes anything until the Director calls it.

// The parsed scene that runs, or null when none is armed or the file was never read. Valid until the next TickScene.
const Scene* LoadedScene();
// The named places the scene resolves `spot:<name>` words against (spots.h; the files beside the scene as of its last read), or null when no scene is armed.
// For the Director's snapshot and its query.spots. Valid until the next TickScene.
const SpotTable* SceneSpotTable();

struct SceneTransport {
    SceneState state = SceneState::kOff;
    double t = 0.0;                  // scene time
    double duration = -1.0;          // the scene's `end`, -1 = none
    bool held = false;               // the Director holds the clock (pause or seek)
    bool frozen = false;             // ... and simulation is paused by the game's pause manager
    int pending_steps = 0;           // updates left of a step
    bool pinned = false;             // a seek keeps the clock at its time
    bool holding_for_ready = false;  // before t = 0 the clock waits for the cars and the streaming (SetSceneReadyGate)
    uint64_t updates = 0;            // updates run with a scene loaded
};
SceneTransport GetSceneTransport();
// True while the scene runner owns the simulation pause. Camera and Director code use this to keep their controls live.
bool SceneWorldPauseOwned();

// Only a staged load can finish waiting for the world while the scene clock is held.
constexpr bool SceneHoldPausesClock(SceneClock::State state, bool staged_load) {
    return !staged_load || state != SceneClock::State::kWaiting;
}

// Hold the scene clock and optionally request the game's simulation pause. Play releases both and drops a seek's pin.
void SceneHold(bool hold, bool freeze_world = true);
// Pins the clock at `t` (0 to the scene's end), held and frozen: exact for the camera, hour and other tracks that are functions of time. With a fixed step,
// kinematic cars use the post-update route pose visible during normal playback at `t`; physical history is not rewound. A scene that has ended is run again first
// (its cars are made again).
void SceneSeekTo(double t, bool freeze_world = true);
// While held: lets this many updates run (the clock moves by their steps, the world runs), then holds again. Exact steps need a fixed step (mcla_fixed_step_fps).
void SceneStepUpdates(int updates);
// Runs the scene again from the start (the cars are made again) and, for t > 0, seeks there.
void SceneRestartAt(double t);

// A live Director override owned by the scene, with its value and save provenance restored on unload.
bool SceneSetLiveSetting(const std::string& name, const std::string& value);

// Director previews are game-thread owned. The label is also read by the overlay.
bool SceneSetPresetPreview(std::optional<mcla::gpu::gfx_preset::Preset> preset);
void SceneSetPresetLabel(std::optional<bool> visible);
bool ScenePresetLabelVisible();
bool ScenePresetWarming();
bool ScenePresetActive();
void SceneRequestPresetCycle();
void SceneSetTakePreset(std::optional<mcla::gpu::gfx_preset::Preset> preset, unsigned warm_mask = 0);

// The scene is this text now (an edit by the Director, an undo): parsed, and, when a scene runs and the Director asked for it (SetSceneSoftReload), loaded in
// place. A text with an error changes nothing.
struct SceneTextResult {
    bool ok = false;
    bool soft = false;
    int errors = 0;
    std::vector<Diagnostic> diagnostics;
};
SceneTextResult SceneLoadText(const std::string& text, const char* by);
// Loaded in place (true) or restarted (false) when the file changes while the scene runs. The Director turns it on while it runs.
void SetSceneSoftReload(bool on);

// A live preview of the world over the timeline: the fields that are set (hour_set, weather >= 0, traffic >= 0, ...) replace what the timeline says.
void SceneSetWorldOverride(const WorldState& w);
void SceneClearWorldOverride();
WorldState SceneWorldOverride(bool* on);

// The runner reports a scene load or rejection, or a key coming due. A soft load
// updates the scene in place. The by argument records the source of the load.
struct SceneObserver {
    void (*loaded)(const std::string& path, const std::string& text, bool ok, int errors, bool soft, const char* by);
    void (*key)(const Event& event, double t);
    bool (*can_start)(const std::string& path) = nullptr;
    void (*started)(const std::string& path) = nullptr;
};

inline bool SceneCanStart(const SceneObserver* observer, const std::string& path) {
    return !observer || !observer->can_start || observer->can_start(path);
}

inline SceneClock::Step AdvanceSceneClock(SceneClock& clock, const SceneObserver* observer, const std::string& path,
                                          bool ready, bool paused, double dt, double duration) {
    const bool waiting_to_start = clock.state() == SceneClock::State::kWaiting && !SceneCanStart(observer, path);
    return clock.Advance(ready, paused || waiting_to_start, dt, duration);
}

void SetSceneObserver(const SceneObserver* observer);
// Before t = 0 the clock holds until this says true (the cars are made, the streaming is done), for at most 30 s. Null: no gate.
void SetSceneReadyGate(bool (*gate)());

}  // namespace mc::cinematic
