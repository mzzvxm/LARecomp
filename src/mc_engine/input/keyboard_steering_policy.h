#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace larecomp::keyboard_steering {

// ReplayMgr initialization marks playback with bit 3 and recording with bit 4.
inline bool ReplayPlaying(uint8_t flags) { return (flags & 0x08) != 0; }
inline bool AllowKeyboardAxis(bool replay_playing) { return !replay_playing; }

template<class ReadPointer, class ReadByte, class Readable, class Warn>
bool ReplayPlayback(bool have_base, ReadPointer pointer, ReadByte byte, Readable readable, Warn warn) {
    constexpr uint32_t singleton = 0x8286EC70, flags_offset = 2620;
    if (!have_base) return false;
    if (!readable(singleton, 4)) { warn(singleton); return false; }
    const uint32_t manager = pointer(singleton);
    if (!manager) return false;
    if (manager > UINT32_MAX - flags_offset || !readable(manager + flags_offset, 1)) {
        warn(manager); return false;
    }
    return ReplayPlaying(byte(manager + flags_offset));
}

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

struct PollSnapshot {
    bool in_update = false, local = false, keyboard_won = false, synthetic = false, valid = false;
    int16_t final_axis = 0, keyboard_axis = 0;
};

// Raw facts sampled by the game thread; key words identify both bindings and
// currently held keys so an unrelated key cannot keep ownership alive.
struct SteeringSnapshot {
    PollSnapshot poll{};
    bool local_control = false, pressed = false, focused = false, overlay = false, menu = false;
    bool keyboard_enabled = false, ramp_enabled = false, wheel_present = false, wheel_on = false;
    bool replay_playing = false;
    std::array<uint64_t, 4> bindings{}, held_keys{};
    uint64_t poll_release = 0, current_release = 0;
    uint32_t index = 0, physics = 0, player_physics = 0;
};

inline RateInputs InputsFromSnapshot(const SteeringSnapshot& s) {
    bool held = false;
    for (size_t i = 0; i < s.bindings.size(); ++i) held |= (s.bindings[i] & s.held_keys[i]) != 0;
    return {.in_update=s.poll.in_update, .key_won=s.poll.keyboard_won, .synthetic=s.poll.synthetic,
            .final_axis_matches=s.poll.valid && s.poll.final_axis == s.poll.keyboard_axis,
            .local_control=s.local_control && s.poll.local, .pressed=s.pressed, .held=held,
            .release_current=s.poll_release == s.current_release, .focused=s.focused,
            .overlay=s.overlay, .menu=s.menu, .keyboard_enabled=s.keyboard_enabled,
            .ramp_enabled=s.ramp_enabled, .wheel_present=s.wheel_present, .wheel_on=s.wheel_on,
            .replay_playing=s.replay_playing, .index=s.index, .physics=s.physics, .player_physics=s.player_physics};
}

inline bool KeyboardPollOwnsAxis(bool in_update, bool local, bool won, bool synthetic, bool axis_matches) {
    return in_update && local && won && !synthetic && axis_matches;
}

inline bool KeyboardOwnsRate(const RateInputs& i) {
    return KeyboardPollOwnsAxis(i.in_update, i.local_control, i.key_won, i.synthetic, i.final_axis_matches) &&
           IsPlayerControl(i.index, i.physics, i.player_physics) && i.pressed && i.held && i.release_current &&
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
    void Begin() { poll_ = {}; poll_.in_update = true; }
    void End() { poll_ = {}; }
    void FinalPoll(uint32_t user, bool valid, bool keyboard_won, bool synthetic, int16_t final_axis, int16_t keyboard_axis) {
        const uint32_t local = user & 0xff;
        if (poll_.in_update && (local == 0 || local == 0xff))
            poll_ = {true, true, keyboard_won, synthetic, valid, final_axis, keyboard_axis};
    }
    PollSnapshot Poll() const { return poll_; }
    bool MaybeKeyboard() const {
        return KeyboardPollOwnsAxis(poll_.in_update, poll_.local, poll_.keyboard_won, poll_.synthetic,
                                    poll_.valid && poll_.final_axis == poll_.keyboard_axis);
    }
private:
    PollSnapshot poll_{};
};

inline thread_local FrameSource frame_source;

// The game still chooses and clamps its target. A fast approach lets the
// keyboard's own live ramp supply the rate; 4096 covers a two-unit reversal
// in one update down to 1/2048 s, without changing the game's other sources.
inline double AdjustRate(double rate, bool keyboard) {
    return keyboard ? std::max(rate, 4096.0) : rate;
}

inline double ApplyRate(double rate, const SteeringSnapshot& snapshot) {
    return AdjustRate(rate, KeyboardOwnsRate(InputsFromSnapshot(snapshot)));
}

}  // namespace larecomp::keyboard_steering
