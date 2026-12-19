#pragma once

#include <algorithm>
#include <cstdint>

namespace larecomp::keyboard_steering {

// ReplayMgr initialization marks playback with bit 3 and recording with bit 4.
inline bool ReplayPlaying(uint8_t flags) { return (flags & 0x08) != 0; }
inline bool AllowKeyboardAxis(bool replay_playing) { return !replay_playing; }

inline bool IsPlayerControl(uint32_t index, uint32_t physics, uint32_t player_physics) {
    return index == 0 && physics != 0 && physics == player_physics;
}

struct RateInputs {
    bool in_update = false, key_won = false, synthetic = false, final_axis_matches = false;
    bool local_control = false, pressed = false, held = false;
    bool release_current = false, focused = false, overlay = false, menu = false;
    bool keyboard_enabled = false, ramp_enabled = false, wheel_present = false, wheel_on = false;
    bool replay_playing = false;
    uint32_t index = 0, physics = 0, player_physics = 0;
};

inline bool KeyboardOwnsRate(const RateInputs& i) {
    return i.in_update && i.key_won && !i.synthetic && i.final_axis_matches &&
           i.local_control && IsPlayerControl(i.index, i.physics, i.player_physics) && i.pressed && i.held && i.release_current &&
           i.focused && !i.overlay && !i.menu && i.keyboard_enabled && i.ramp_enabled &&
           !i.wheel_present && !i.wheel_on && !i.replay_playing;
}

inline bool FreshWheel(bool mode_allows, int64_t sample_ns, int64_t now_ns) {
    return mode_allows && sample_ns != 0 && now_ns >= sample_ns && now_ns - sample_ns <= 500'000'000;
}

// Never carry ownership across an update or infer it from the prompt device.
// Only the final local pad state can mark keyboard steering as the winner.
class FrameSource {
public:
    void Begin() { inputs_ = {}; inputs_.in_update = true; }
    void End() { inputs_ = {}; }
    void FinalLocalPoll(bool keyboard_won, bool synthetic, bool final_axis_matches) {
        if (inputs_.in_update) {
            inputs_.local_control = true;
            inputs_.key_won = keyboard_won;
            inputs_.synthetic = synthetic;
            inputs_.final_axis_matches = final_axis_matches;
        }
    }
    RateInputs Inputs() const { return inputs_; }
    bool MaybeKeyboard() const {
        return inputs_.in_update && inputs_.local_control && inputs_.key_won &&
               !inputs_.synthetic && inputs_.final_axis_matches;
    }
private:
    RateInputs inputs_{};
};

inline thread_local FrameSource frame_source;

// The game still chooses and clamps its target. A fast approach lets the
// keyboard's own live ramp supply the rate; 4096 covers a two-unit reversal
// in one update down to 1/2048 s, without changing the game's other sources.
inline double AdjustRate(double rate, bool keyboard) {
    return keyboard ? std::max(rate, 4096.0) : rate;
}

}  // namespace larecomp::keyboard_steering
