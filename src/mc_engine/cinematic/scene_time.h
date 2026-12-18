#pragma once

#include <algorithm>
#include <cstdint>

namespace mc::cinematic {

// The transport state is shared with the host tests so its lifecycle matches the state the scene runner uses.
struct SceneHoldState {
    bool held = false;
    bool frozen = false;
    int pending_steps = 0;

    void Hold(bool on, bool freeze_world) {
        pending_steps = 0;
        held = on;
        frozen = on && freeze_world;
    }

    void Seek(bool freeze_world) {
        pending_steps = 0;
        held = true;
        frozen = freeze_world;
    }

    void Step(int updates) { pending_steps = std::max(0, updates); }

    void StepFinished() {
        if (pending_steps > 0) --pending_steps;
    }

    void Clear() { *this = SceneHoldState{}; }
};

enum class SceneHoldTransition { kHold, kSeek, kStep, kStepFinished, kRestart, kClear };

// Apply the transport change and publish the corresponding pause request at
// the same command boundary. The callback also updates the timer override.
template <typename Reconcile>
void TransitionSceneHold(SceneHoldState& hold, SceneHoldTransition transition, bool value, bool freeze_world,
                         int steps, Reconcile reconcile) {
    switch (transition) {
        case SceneHoldTransition::kHold: hold.Hold(value, freeze_world); break;
        case SceneHoldTransition::kSeek: hold.Seek(freeze_world); break;
        case SceneHoldTransition::kStep: hold.Step(steps); break;
        case SceneHoldTransition::kStepFinished: hold.StepFinished(); break;
        case SceneHoldTransition::kRestart: hold.Hold(value, true); break;
        case SceneHoldTransition::kClear: hold.Clear(); break;
    }
    reconcile();
}

template <typename Restart, typename Reconcile>
void RestartSceneHold(SceneHoldState& hold, bool pinned, Restart restart, Reconcile reconcile) {
    hold.Clear();
    restart(pinned);
    TransitionSceneHold(hold, SceneHoldTransition::kRestart, pinned, true, 0, reconcile);
}

enum class WorldPauseRequest { kNone, kPauseSimulation, kResumeSimulation, kFrameAdvance, kYieldToGamePause };
enum class WorldPauseTimeout { kNone, kPause, kResume };

inline constexpr bool SceneUpdateBlockedByGamePause(bool manager_paused, bool scene_owns_pause, bool pause_menu_open = false) {
    return manager_paused && (!scene_owns_pause || pause_menu_open);
}

// The Director requests the game's full simulation pause without opening its pause menu.
constexpr uint32_t PauseManagerCode(WorldPauseRequest request) {
    switch (request) {
        case WorldPauseRequest::kPauseSimulation: return 1;
        case WorldPauseRequest::kResumeSimulation: return 2;
        case WorldPauseRequest::kFrameAdvance: return 6;
        case WorldPauseRequest::kYieldToGamePause: return 0;
        case WorldPauseRequest::kNone: return 0;
    }
    return 0;
}

// Tracks only pause requests owned by the scene runner. The game's pause flag remains authoritative when another system owns it.
class WorldPauseLease {
  public:
    // At 60 updates per second this allows five seconds for the manager to
    // acknowledge a request. Count updates, not reconciliation calls.
    static constexpr int kAcknowledgementLimit = 300;

    WorldPauseRequest Request(bool enabled, bool wants_hold, bool game_paused, bool manager_paused, int pending_steps) {
        release_requested_ = !enabled || !wants_hold;
        if (release_requested_) pause_timed_out_ = false;
        ObserveSteps(pending_steps);
        ObserveManagerPause(manager_paused);
        return Next(enabled, wants_hold, game_paused, manager_paused, pending_steps);
    }

    WorldPauseRequest Next(bool enabled, bool wants_hold, bool game_paused, bool manager_paused, int pending_steps) const {
        if (game_paused && owned_) return WorldPauseRequest::kYieldToGamePause;
        if (pause_pending_ || resume_pending_) return WorldPauseRequest::kNone;
        if (!enabled || !wants_hold || game_paused) return owned_ ? WorldPauseRequest::kResumeSimulation : WorldPauseRequest::kNone;
        if (pause_timed_out_) return WorldPauseRequest::kNone;
        if (!owned_ || !manager_paused) return WorldPauseRequest::kPauseSimulation;
        if (pending_steps > 0 && pending_steps != last_step_request_) return WorldPauseRequest::kFrameAdvance;
        return WorldPauseRequest::kNone;
    }

    void Queued(WorldPauseRequest request, int pending_steps) {
        switch (request) {
            case WorldPauseRequest::kPauseSimulation:
                owned_ = true;
                pause_pending_ = true;
                resume_pending_ = false;
                pending_updates_ = 0;
                break;
            case WorldPauseRequest::kResumeSimulation:
                resume_pending_ = true;
                pause_pending_ = false;
                pending_updates_ = 0;
                break;
            case WorldPauseRequest::kYieldToGamePause:
                owned_ = false;
                pause_pending_ = false;
                resume_pending_ = false;
                release_requested_ = false;
                pending_updates_ = 0;
                last_step_request_ = -1;
                break;
            case WorldPauseRequest::kFrameAdvance:
                last_step_request_ = pending_steps;
                break;
            case WorldPauseRequest::kNone:
                break;
        }
    }

    void ObserveSteps(int pending_steps) {
        if (pending_steps == 0) last_step_request_ = -1;
    }

    void ObserveManagerPause(bool manager_paused) {
        if (manager_paused) {
            pause_pending_ = false;
            if (!resume_pending_) pending_updates_ = 0;
        } else if (resume_pending_) {
            owned_ = false;
            resume_pending_ = false;
            release_requested_ = false;
            last_step_request_ = -1;
            pending_updates_ = 0;
        }
    }

    WorldPauseTimeout AdvanceManagerWait(bool manager_paused) {
        ObserveManagerPause(manager_paused);
        if ((!pause_pending_ && !resume_pending_) || ++pending_updates_ < kAcknowledgementLimit)
            return WorldPauseTimeout::kNone;
        const bool pause_failed = pause_pending_;
        Reset();
        // Do not repeatedly request a pause the manager is dropping. A new
        // transport hold can try again after the current hold is released.
        pause_timed_out_ = pause_failed;
        return pause_failed ? WorldPauseTimeout::kPause : WorldPauseTimeout::kResume;
    }

    void Reset() {
        owned_ = false;
        pause_pending_ = false;
        resume_pending_ = false;
        release_requested_ = false;
        pause_timed_out_ = false;
        pending_updates_ = 0;
        last_step_request_ = -1;
    }

    bool Owns() const { return owned_; }
    bool ReleasePending() const { return owned_ && release_requested_; }

  private:
    bool owned_ = false;
    bool pause_pending_ = false;
    bool resume_pending_ = false;
    bool release_requested_ = false;
    bool pause_timed_out_ = false;
    int pending_updates_ = 0;
    int last_step_request_ = -1;
};

// Keep the lease transition and the request sent to the game's pause manager in
// one host-testable path. `dispatch` returns false if the guest request could
// not be sent, matching the runtime's missing-function behavior.
template <typename Dispatch>
WorldPauseRequest ReconcileWorldPauseLease(WorldPauseLease& lease, bool enabled, bool wants_hold, bool game_paused,
                                          bool manager_paused, int pending_steps, Dispatch dispatch) {
    const WorldPauseRequest request = lease.Request(enabled, wants_hold, game_paused, manager_paused, pending_steps);
    if (request == WorldPauseRequest::kYieldToGamePause) {
        lease.Queued(request, pending_steps);
        return request;
    }
    if (request == WorldPauseRequest::kNone) return request;
    if (!dispatch(request)) {
        return request;
    }
    lease.Queued(request, pending_steps);
    return request;
}

// Scene end, failure, unload and menu stand-down all reconcile through this
// same tested path so a Director lease cannot outlive the running scene.
template <typename Dispatch>
WorldPauseRequest ReleaseScenePauseForStandDown(WorldPauseLease& lease, bool manager_paused,
                                                bool game_paused, Dispatch dispatch, bool keep_hold) {
    if (keep_hold) return WorldPauseRequest::kNone;
    return ReconcileWorldPauseLease(lease, false, false, game_paused, manager_paused, 0, dispatch);
}

// Continue a stand-down after the scene has stopped ticking. The manager can
// acknowledge the pause and the subsequent resume on different updates.
template <typename Dispatch>
void ServiceScenePauseRelease(WorldPauseLease& lease, bool manager_paused, bool game_paused, Dispatch dispatch) {
    if (lease.ReleasePending()) ReleaseScenePauseForStandDown(lease, manager_paused, game_paused, dispatch, false);
}

inline constexpr bool WantsWorldPause(bool held, bool frozen, bool game_paused) {
    return !game_paused && held && frozen;
}

inline constexpr bool HoldsScaledTimer(bool held, bool frozen, bool warming, bool game_paused, int pending_steps) {
    const bool loading = held && !frozen;
    return !game_paused && !loading && (frozen || warming) && pending_steps == 0;
}

// A transport command can arrive between scene ticks, after the timer has already been given its previous override.
// Return the value to publish at that command boundary as well as from the ordinary scene update.
inline constexpr double TransportTimeScaleOverride(bool held, bool frozen, bool warming, bool game_paused, int pending_steps,
                                                   bool authored, double authored_scale) {
    if (game_paused) return -1.0;
    if (HoldsScaledTimer(held, frozen, warming, false, pending_steps)) return 0.0;
    if (held && !frozen) return -1.0;
    return authored ? authored_scale : -1.0;
}

inline constexpr bool CanSettleScene(bool engine_paused, bool scene_owns_pause, bool pause_menu_open = false) {
    return !pause_menu_open && (!engine_paused || scene_owns_pause);
}

inline constexpr int HeldCameraRigOverride(bool scene_owns_pause, bool pause_menu_open, int requested_rig,
                                           int current_rig) {
    return scene_owns_pause && !pause_menu_open && requested_rig >= 0 && requested_rig <= 4
               ? requested_rig
               : current_rig;
}

}  // namespace mc::cinematic
