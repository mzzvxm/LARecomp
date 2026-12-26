#pragma once
//
// What the game's force feedback effects add up to, with no device and no clock of its own, so that
// wheel_ffb_test.cpp can play them. wheel_ffb.cpp keeps the mirror and sends the result.
//
// The game's own shapes (from its code): the pull against the front tyres is a constant with no end that it
// rewrites in steps of a fifth of full scale; the road is a square wave with no end, 100 ms a period; a hit is
// a constant and a square wave of 150 ms; centring and damping are a spring and a damper.
//

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>

namespace larecomp::wheel::ffb {

// The effect struct the game hands XInputdFFSetEffect / UpdateEffect (sub_82465F70): 29 words
// are kept. [0] id, [1] PID type (1 constant, 2 ramp, 3 square, 4 sine, 5 triangle, 6/7 saw,
// 8 spring, 9 damper), [4] duration ms (-1 infinite), [5] delay ms, [11..] the parameters.
constexpr int kEffectWords = 29;

struct Fx {
    int32_t w[kEffectWords] = {};
    bool started = false;
    bool stopped = false;  // stopped by the game and not written since
    int64_t start = 0;     // ms
};
using Mirror = std::unordered_map<int32_t, Fx>;

// SetEffect or UpdateEffect. True when the effect is new here.
inline bool WriteEffect(Mirror& mirror, const int32_t* w, bool update, int64_t now_ms) {
    auto it = mirror.find(w[0]);
    const bool fresh = it == mirror.end();
    Fx& fx = fresh ? mirror[w[0]] : it->second;
    std::memcpy(fx.w, w, sizeof(fx.w));
    fx.stopped = false;
    // An update for an effect this side never saw (the engine was re-armed under a running
    // game) carries everything, and an infinite effect the game is still rewriting is running.
    if (fresh && update && fx.w[4] < 0) {
        fx.started = true;
        fx.start = now_ms;
    }
    return fresh;
}

inline void StartEffect(Mirror& mirror, int32_t id, int64_t now_ms) {
    auto it = mirror.find(id);
    if (it == mirror.end()) return;
    Fx& fx = it->second;
    // After a jump or a pause the game starts again everything it stopped, its last hit included, without writing it.
    // A new hit is written first. So a hit that was stopped and not written since stays over.
    if (fx.stopped && fx.w[4] >= 0) return;
    fx.stopped = false;
    fx.started = true;
    fx.start = now_ms;
}

inline void StopEffect(Mirror& mirror, int32_t id) {
    auto it = mirror.find(id);
    if (it == mirror.end()) return;
    it->second.started = false;
    it->second.stopped = true;
}

// A spring or damper to play: k is the stiffness (0..1 of the device's maximum), sat the most force it may
// reach (0..1 of the wheel's full force, before strength), off the centre of a spring (-1..1).
struct Cond {
    bool on = false;
    float k = 0.0f;
    float sat = 0.0f;
    float off = 0.0f;
    float soft_gain = 1.0f;  // stiffness per unit of lock when a spring has to be played in software
};

// Each force part is -1..1 of the wheel's full force, before strength.
struct Mix {
    float steady = 0.0f;  // constants with no end: eased before they are sent (StepFilter, Smooth)
    bool steady_on = false;
    float half_step = 0.0f;  // half of one of the game's steps, at this boost
    float jolt = 0.0f;    // constants of a hit
    float rumble = 0.0f;  // the periodic effects, held to kRoadRumble and kHitRumble
    bool periodic = false;
    int unsupported = 0;  // the type of an effect that is running and is not played
    Cond spring;
    Cond damper;
};

// The most the square waves may swing, either way, whatever the boost: full swings at 10 Hz throw a strong wheel
// from side to side. A hit stays well above the road.
inline constexpr float kRoadRumble = 0.15f;
inline constexpr float kHitRumble = 0.40f;

// The game gives that pull in steps of a fifth, and goes back and forth between two of them many times a second
// in a corner. So the force follows a change at once, all but half a step of it, and creeps over the rest: between
// two neighbouring steps it stays put in the middle, and a value that holds is reached in about a second.
inline constexpr float kGameStep = 25.4f / 127.0f;
inline constexpr float kCreepSeconds = 0.4f;

class StepFilter {
public:
    float Feed(float in, float half_step, float dt) {
        // Nothing is taken at once: a push that was there for a moment must not linger.
        out_ = in == 0.0f ? 0.0f : std::clamp(out_, in - half_step, in + half_step);
        out_ += (in - out_) * (1.0f - std::exp(-dt / kCreepSeconds));
        return out_;
    }
    void Reset() { out_ = 0.0f; }

private:
    float out_ = 0.0f;
};

// The game's steps come with no ramp. This much of a low pass takes the edge off them: a step is two thirds
// there after 40 ms and nine tenths after 90.
inline constexpr float kSmoothSeconds = 0.04f;

inline float Smooth(float level, float target, float dt) {
    return level + (target - level) * (1.0f - std::exp(-dt / kSmoothSeconds));
}

inline float Wave(int type, float ph) {
    switch (type) {
        case 3: return ph < 0.5f ? 1.0f : -1.0f;                          // square
        case 4: return std::sin(6.2831853f * ph);                         // sine
        case 5: return 1.0f - 4.0f * std::fabs(ph - 0.5f);                // triangle
        case 6: return 2.0f * ph - 1.0f;                                  // saw up
        case 7: return 1.0f - 2.0f * ph;                                  // saw down
        default: return 0.0f;
    }
}

struct MixIn {
    int64_t now_ms = 0;
    float speed_ms = 0.0f;
    int boost = 100;         // wheel_ffb_boost, %
    int centring = 40;       // wheel_ffb_centering, %
    bool car_driven = true;  // the game is working out the forces of a car being driven, this moment
};

// What the game has running, with our centring when the game runs no spring of its own.
inline Mix GatherMix(Mirror& mirror, const MixIn& in) {
    Mix m;
    float steady = 0.0f, jolt = 0.0f, road = 0.0f, hit = 0.0f;
    const float boost = std::clamp(in.boost, 100, 500) / 100.0f;
    for (auto& kv : mirror) {
        Fx& fx = kv.second;
        if (!fx.started) continue;
        const int type = fx.w[1];
        const int dur = fx.w[4];
        const int delay = std::max(0, fx.w[5]);
        const int64_t since = in.now_ms - fx.start;
        if (since < delay) continue;
        if (dur >= 0 && since >= static_cast<int64_t>(delay) + dur) {
            fx.started = false;  // ran its course
            continue;
        }
        const bool endless = dur < 0;
        // Not every way out of driving stops the pull against the tyres (a restart does not): the game only stops
        // writing it. So a force with no end is played only while a car is being driven.
        if (endless && !in.car_driven && type >= 1 && type <= 7) continue;
        switch (type) {
            case 1:  // constant: [11] magnitude, +-127 full scale; positive pushes towards positive steering
                (endless ? steady : jolt) += static_cast<float>(fx.w[11]) / 127.0f;
                m.steady_on = m.steady_on || endless;
                break;
            case 3: case 4: case 5: case 6: case 7: {  // periodic: [11] magnitude, [12] offset, [14] period ms
                const float period = fx.w[14] > 0 ? static_cast<float>(fx.w[14]) : 100.0f;
                const float ph = std::fmod(static_cast<float>(since - delay) / period, 1.0f);
                (endless ? road : hit) +=
                    (static_cast<float>(fx.w[11]) * Wave(type, ph) + static_cast<float>(fx.w[12])) / 127.0f;
                m.periodic = true;
                break;
            }
            case 8:    // spring: [11] offset, [12] / [13] coefficients (right / left), [14] / [15] saturation
            case 9: {  // damper: same layout
                Cond& c = type == 8 ? m.spring : m.damper;
                const float k = static_cast<float>(std::max(fx.w[12], fx.w[13])) / 127.0f;
                const float sat = static_cast<float>(std::max(fx.w[14], fx.w[15])) / 255.0f;
                if (!c.on || k * sat > c.k * c.sat) {
                    c = type == 8 ? Cond{true, k, sat, static_cast<float>(fx.w[11]) / 127.0f, 6.5f}
                                  : Cond{true, k, sat, 0.0f, 1.0f};
                }
                break;
            }
            default:
                m.unsupported = type;
                break;
        }
    }
    m.steady = std::clamp(steady * boost, -1.0f, 1.0f);
    m.half_step = 0.5f * kGameStep * boost;
    m.jolt = std::clamp(jolt * boost, -1.0f, 1.0f);
    m.rumble = std::clamp(std::clamp(road * boost, -kRoadRumble, kRoadRumble) +
                              std::clamp(hit * boost, -kHitRumble, kHitRumble),
                          -kHitRumble, kHitRumble);
    if (m.spring.on) m.spring.sat = std::min(1.0f, m.spring.sat * boost);
    if (m.damper.on) m.damper.k = std::min(1.0f, m.damper.k * boost);

    // Centring: a wheel that nothing centres stays wherever it is let go, so while the game runs no spring ours does.
    // Light when parked, full from about 20 m/s, like a car's self-aligning force, with a light damper so the
    // stiffness does not ring. While the game's spring runs, nothing of ours is added to it.
    const int centring = std::clamp(in.centring, 0, 100);
    if (centring > 0 && !m.spring.on) {
        const float c = centring / 100.0f;
        const float sf = std::clamp(0.35f + 0.65f * in.speed_ms / 20.0f, 0.35f, 1.0f);
        m.spring = Cond{true, 1.0f, c * sf, 0.0f, 6.5f};
        if (!m.damper.on) m.damper = Cond{true, 0.5f, 0.35f * c, 0.0f, 1.0f};
    }
    return m;
}

}  // namespace larecomp::wheel::ffb
