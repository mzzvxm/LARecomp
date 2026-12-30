#pragma once

#include <cmath>
#include <cstdint>
#include <optional>

namespace larecomp::tod {

// Sample the winning source once per update. A negative clock hour means the
// real clock is disabled. The lower-priority sources are read only if needed.
template <typename ReadClock, typename ReadHeldHour>
constexpr float ResolvePin(int scene_milli, int shot_milli, bool hold,
                           ReadClock read_clock, ReadHeldHour read_held_hour) {
    const int requested = scene_milli >= 0 ? scene_milli : shot_milli;
    float hour;
    if (requested >= 0) {
        hour = static_cast<float>(requested) / 1000.0f;
    } else {
        hour = read_clock();
        if (hour < 0.0f) {
            if (!hold) return -1.0f;
            hour = read_held_hour();
        }
    }

    while (hour >= 24.0f) hour -= 24.0f;
    return hour < 0.0f ? 0.0f : hour;
}

// The sky to force this update, or -1 for the game's own: scene, shot, setting, fetched real; not in a garage.
constexpr int ResolveSky(int scene_index, int shot_index, int setting_index,
                         int real_index, bool real, bool garage) {
    if (garage) return -1;
    if (scene_index >= 0 && scene_index < 4) return scene_index;
    if (shot_index >= 0 && shot_index < 4) return shot_index;
    if (setting_index >= 0 && setting_index < 4) return setting_index;
    if (real && real_index >= 0 && real_index < 4) return real_index;
    return -1;
}
// True when the four weather weights are the one-hot weights of `index`.
inline bool IsOneHotSky(const float weights[4], int index) {
    if (index < 0 || index >= 4) return false;
    for (int i = 0; i < 4; ++i) {
        const float want = i == index ? 1.0f : 0.0f;
        if (std::fabs(weights[i] - want) > 1e-4f) return false;
    }
    return true;
}
// While the day runs by itself, the setting follows the world's hour: `followed` is the last hour written to
// it, below 0 before the first. A setting that reads anything else is an hour the player has just picked, and
// the day goes on from there. The hour of a settings file is not one: it is read before the first write.
inline std::optional<float> PickedHour(double setting, float followed) {
    if (followed < 0.0f || !(setting >= 0.0 && setting <= 24.0)) return std::nullopt;
    const float hour = static_cast<float>(setting);
    if (std::fabs(hour - followed) <= 0.005f) return std::nullopt;
    return hour >= 24.0f ? hour - 24.0f : hour;
}

// The game's own "the day runs" flag while an hour is held. The hold clears it every update, so that the
// clock stands still, and hands it back at the end. The game's scripts turn it off and on too (loading a
// session, a cutscene), each putting back what it found. They get and set the value kept here, not the
// cleared flag: a hold used to end with the day standing for the rest of the session.
class HeldDay {
public:
    // One update with a held hour. `runs` is the flag as the game left it, before the hold clears it.
    void Hold(uint32_t manager, bool runs) {
        runs_ = manager == manager_ ? runs_ || runs : runs;
        manager_ = manager;
    }
    bool Holds(uint32_t manager) const { return manager_ != 0 && manager_ == manager; }
    // What the flag would be without the hold, and a script's new value for it.
    bool Runs() const { return runs_; }
    void Script(bool runs) { runs_ = runs; }
    // One update without: the flag to hand back, or none if no hour was held on this manager.
    std::optional<bool> Release(uint32_t manager) {
        const bool held = Holds(manager);
        manager_ = 0;
        return held ? std::optional(runs_) : std::nullopt;
    }

private:
    uint32_t manager_ = 0;
    bool runs_ = true;
};

// One log line per change of the forced sky. Some screens have the game write its own sky back every
// frame, so ours is forced every frame there: a line per write filled a player's log.
class ForcedSkyLog {
public:
    // True when `index` is not the sky the last line named.
    bool Changed(int index) {
        if (index == logged_) return false;
        logged_ = index;
        return true;
    }
    // Forcing stopped: the next forced sky is a change again.
    void Released() { logged_ = -1; }

private:
    int logged_ = -1;
};

// A scene's repeated writes over a held sky or hour are summed into one log line, closed after kIdleMs idle.
struct TakeoverSummary {
    int game = 0, want = 0; uint32_t times = 0;
    bool Any() const { return times != 0; }
};
class SceneTakeover {
public:
    static constexpr int64_t kIdleMs = 1000;
    std::optional<TakeoverSummary> Observe(int game, int want, int64_t now_ms) {
        auto out = summary_.Any() && (now_ms - last_ >= kIdleMs || want != summary_.want)
                       ? std::optional<TakeoverSummary>(Take()) : std::nullopt;
        if (game == want) return out;
        if (!summary_.Any()) summary_.want = want;
        summary_.game = game;
        ++summary_.times;
        last_ = now_ms;
        return out;
    }
    std::optional<TakeoverSummary> Tick(int64_t now_ms) {
        if (summary_.Any() && now_ms - last_ >= kIdleMs) return Take();
        return std::nullopt;
    }
    std::optional<TakeoverSummary> Release() { return summary_.Any() ? std::optional(Take()) : std::nullopt; }
private:
    TakeoverSummary Take() { const auto out = summary_; summary_ = {}; return out; }
    TakeoverSummary summary_{};
    int64_t last_ = 0;
};
}  // namespace larecomp::tod
