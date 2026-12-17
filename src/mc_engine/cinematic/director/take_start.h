#pragma once

#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>

#include "../scene_runtime.h"
#include "session_settle.h"

namespace mc::cinematic::director {

enum class TakeStartAction { kHold, kSeek, kStart, kFailBadge, kFailWorld, kFailTime, kFailCars, kFailSettle };

inline bool CanAdoptTakeStart(const SceneTransport& scene, bool reuse_start, bool preset_pass) {
    return reuse_start && !preset_pass && scene.state == SceneState::kRunning && scene.t == 0.0 &&
           scene.held && !scene.frozen && !scene.pinned && scene.pending_steps == 0;
}

struct TakeStreaming {
    static constexpr float kNoPendingSector = 100'000.0f;
    float pending_distance = 0.0f;
    float radius = 0.0f;
    int32_t clear_updates = 0;

    bool Known() const { return std::isfinite(pending_distance) && std::isfinite(radius) && radius > 0.0f; }
    bool Empty() const { return Known() && pending_distance == kNoPendingSector; }

    std::optional<bool> Ready() const {
        if (!Known()) return std::nullopt;
        // An empty queue passes on its own. With a pending sector, the game's
        // load radius must be clear and the streamer must have quieted down.
        return Empty() || (pending_distance > radius && clear_updates > 4);
    }
};

TakeStreaming ReadTakeStreaming();

struct TakeStartSignals {
    std::optional<bool> streaming_ready;
    std::optional<bool> loading_badge;
    bool scene_at_start = false;
    bool world_ready = false;
    bool paused = false;  // an external game pause; a Director-owned world hold is eligible
    bool cars_ready = false;
    bool cars_expired = false;
    bool needs_seek = false;
    uint64_t present = 0;
    uint64_t generation = 0;
    double game_step = 0.0;
    std::chrono::steady_clock::duration elapsed{};

    bool WorldReady() const { return world_ready && !paused && streaming_ready.value_or(false) && loading_badge == false; }
};

struct TakeStartWait {
    SessionSettle settle;
    double ready_game_seconds = 0.0;
    std::optional<std::chrono::steady_clock::duration> badge_unreadable_since;
};

struct TakeStartDecision {
    TakeStartWait wait;
    TakeStartAction action;
};

// A held timeline still lets the game update, including the streamer and the UI.
inline TakeStartDecision DecideTakeStart(TakeStartWait wait, const TakeStartSignals& s) {
    constexpr auto kPhaseLimit = std::chrono::seconds(90);
    constexpr auto kBadgeGrace = std::chrono::seconds(3);
    // Newly streamed ground and distant detail continue fading in on the game clock.
    constexpr double kFadeSeconds = 0.6;
    const bool world_ready = s.WorldReady();
    const bool ready = world_ready && s.scene_at_start && s.cars_ready;
    const auto previous_start = wait.settle.start;
    const auto previous_generation = wait.settle.generation;
    const bool presents_ready = wait.settle.Observe(ready, s.present, 20, s.generation);
    if (!ready || previous_start != wait.settle.start || previous_generation != s.generation) {
        wait.ready_game_seconds = 0.0;
    } else if (std::isfinite(s.game_step) && s.game_step > 0.0) {
        wait.ready_game_seconds += s.game_step;
    }
    if (presents_ready && wait.ready_game_seconds >= kFadeSeconds) {
        return {wait, s.needs_seek ? TakeStartAction::kSeek : TakeStartAction::kStart};
    }
    if (s.world_ready && !s.paused && !s.loading_badge.has_value()) {
        if (!wait.badge_unreadable_since) wait.badge_unreadable_since = s.elapsed;
        if (s.elapsed - *wait.badge_unreadable_since >= kBadgeGrace || s.elapsed >= kPhaseLimit)
            return {wait, TakeStartAction::kFailBadge};
    } else {
        wait.badge_unreadable_since.reset();
    }
    if (world_ready && s.scene_at_start && !s.cars_ready && s.cars_expired) return {wait, TakeStartAction::kFailCars};
    if (s.elapsed < kPhaseLimit) return {wait, TakeStartAction::kHold};
    if (!world_ready) return {wait, TakeStartAction::kFailWorld};
    if (!s.scene_at_start) return {wait, TakeStartAction::kFailTime};
    if (!s.cars_ready) return {wait, TakeStartAction::kFailCars};
    return {wait, TakeStartAction::kFailSettle};
}

}  // namespace mc::cinematic::director
