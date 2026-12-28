// What the damage and the ability charges of the car being driven have to be, with what is in memory now (used by
// car_state_watch.cpp).
//
// As with the nitro in physics_watch.h: the game changes these in few places, all known. Between those places a value that
// moved the way that helps the driver was written by something else.
//
// No game code in here: stock_physics_rules_test.cpp runs it.
#pragma once

#include <algorithm>
#include <cstdint>

namespace larecomp::car_state {

// Goes up by itself, and down only in a place of the game's.
struct Damage {
    float shown = 0.0f;  // what the car has
    float next = 0.0f;   // what the next hit is added to
    bool operator==(const Damage&) const = default;
};

class DamageWatch {
public:
    void Given(const Damage& now) { kept_ = now; }
    Damage Settle(const Damage& now) {
        kept_.shown = Settled(now.shown, kept_.shown);
        kept_.next = Settled(now.next, kept_.next);
        return kept_;
    }

private:
    static float Settled(float now, float kept) { return now > kept ? now : kept; }  // a NaN is not more
    Damage kept_;
};

// Goes down by itself, and up only in a place of the game's.
class ChargeWatch {
public:
    void Given(int32_t now) { kept_ = now; }
    int32_t Settle(int32_t now) { return kept_ = std::min(kept_, now); }
    int32_t kept() const { return kept_; }

private:
    int32_t kept_ = 0;
};

}  // namespace larecomp::car_state
