#pragma once

#include <algorithm>
#include <cstdint>

namespace larecomp::keyboard_steering {

inline bool IsPlayerControl(uint32_t index, uint32_t physics, uint32_t player_physics) {
    return index == 0 && physics != 0 && physics == player_physics;
}

// Never carry ownership across an update or infer it from the prompt device.
// Only the final local pad state can mark keyboard steering as the winner.
class FrameSource {
public:
    void Begin() { in_update_ = true; keyboard_ = false; }
    void End() { in_update_ = false; keyboard_ = false; }
    void FinalLocalPoll(bool keyboard_won, bool synthetic, bool final_axis_matches) {
        if (in_update_) keyboard_ = keyboard_won && !synthetic && final_axis_matches;
    }
    bool Allows(bool local_control, bool key_down, bool focused, bool overlay, bool wheel, bool enabled) const {
        return in_update_ && keyboard_ && local_control && key_down && focused && !overlay && !wheel && enabled;
    }
private:
    bool in_update_ = false;
    bool keyboard_ = false;
};

inline thread_local FrameSource frame_source;

// The game still chooses and clamps its target. A fast approach lets the
// keyboard's own live ramp supply the rate; 4096 covers a two-unit reversal
// in one update down to 1/2048 s, without changing the game's other sources.
inline double AdjustRate(double rate, bool keyboard) {
    return keyboard ? std::max(rate, 4096.0) : rate;
}

}  // namespace larecomp::keyboard_steering
