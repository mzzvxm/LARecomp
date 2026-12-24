// The camera shake's rate (hooks/camera.cpp, sub_82314E58), in plain C++ so that camera_shake_test.cpp can check it without the game.
//
// The game's shake generator adds a fresh random jolt to its waves on every update. On the console that is 30 new positions a second; at a
// higher frame rate the camera was jolted that many times a second instead, each jolt as large, which reads as a much stronger and harsher
// shake. So above 30 updates a second a generator's output is taken 30 times a second and held in between: what is on screen at any moment is
// what the console would show. The 30 a second are of real time: the console draws a jolt per update whatever the game's time scale, so slow
// motion must not make the jolts fewer.
#pragma once

#include <cmath>
#include <cstdint>

namespace larecomp::camshake {

constexpr double kConsoleShakeHz = 30.0;

struct ShakeClock {
    double steps = 0.0;  // console steps since the value in use was taken
    bool taken = false;  // a value is held
};

// Once per update and generator, with the time step the generator was given (game time: 0 when nothing passes) and the frame's real time
// step. True when this update's value is the one to show and to hold. Every update takes its own value at 30 updates a second or fewer,
// when no game time passes, and on the first call.
inline bool ShakeTakesNewValue(ShakeClock& c, double dt, double real_dt) {
    if (!(dt > 0.0)) return true;
    const double frame = (real_dt > 0.0 ? real_dt : dt) * kConsoleShakeHz;  // this update in console steps
    c.steps += frame;
    constexpr double kRound = 0.001;  // 30 updates of 1/60 s are not exactly 15 console steps in floating point
    // Frames at a 30 limit come a millisecond early or late. A frame that long takes its own value, whatever is left over.
    constexpr double kConsoleFrame = 0.95;  // 31.7 ms
    const bool console_frame = frame >= kConsoleFrame;
    if (c.taken && !console_frame && c.steps < 1.0 - kRound) return false;
    c.steps = c.taken && !console_frame ? c.steps - std::floor(c.steps + kRound) : 0.0;
    c.taken = true;
    return true;
}

// camera_shake_scale for the generator's movement of the camera's position (its turning is scaled beside it). offset is the vector as the
// host holds it, lanes reversed: z, y and x are lanes 1 to 3, and lane 0 is not part of the position.
inline void ScaleShakeOffset(float (&offset)[4], double scale) {
    if (scale == 1.0) return;
    for (int lane = 1; lane < 4; ++lane) offset[lane] = static_cast<float>(offset[lane] * scale);
}

// The game's own Camera Shake option is one flag of the player's camera, +89: the shake generator and what starts its shakes. (The byte
// before it, +88, is the Idle Camera option: the event cameras and the crash knocks.) With camera_shake_scale at 0 the camera's updates see
// the flag clear, as with the option off. It is put back afterwards, so the setting applies while driving and the game's option keeps what
// it was.
class ShakeFlagOff {
public:
    // flag: the camera's byte +89. scale: the setting.
    ShakeFlagOff(uint8_t& flag, double scale) : flag_(scale == 0.0 ? &flag : nullptr) {
        if (!flag_) return;
        saved_ = *flag_;
        *flag_ = 0;
    }
    ~ShakeFlagOff() {
        if (flag_) *flag_ = saved_;
    }
    ShakeFlagOff(const ShakeFlagOff&) = delete;
    ShakeFlagOff& operator=(const ShakeFlagOff&) = delete;

private:
    uint8_t* flag_;
    uint8_t saved_ = 0;
};

}  // namespace larecomp::camshake
