#pragma once
// The rules of an online race a host can set: what they are, how they travel and when a car earns its torque boost.
// No game in here (race_rules_test.cpp); race_rules.cpp has the hooks.
#include <algorithm>
#include <cstdint>

namespace larecomp::race_rules {

struct Rules {
    bool two_wheels = true;
    bool hydraulics = false;
    bool shifting = false;
    bool operator==(const Rules&) const = default;
};

// A room the game opens by itself, and what the Create Match screen starts with.
inline constexpr Rules kDefault{};
// The game as it shipped: the room of a host without these rules.
inline constexpr Rules kEverything{true, true, true};

// The host's race options reach every player as one block (session attribute 18), which the game copies whole up to byte
// 19. Of byte 4 it reads the top bit only, and byte 7 is the hole before a 32-bit field. Both carry a mark, so that a
// block from a host without the rules, where they are whatever was in memory, is not taken for one with them.
inline constexpr uint32_t kMarkAt = 4, kRulesAt = 7;
inline constexpr uint8_t kMark = 0x5A, kMarkMask = 0x7F;
inline constexpr uint8_t kRulesMark = 0xA0, kRulesMask = 0xF8;

inline void Write(uint8_t* block, const Rules& rules) {
    block[kMarkAt] = uint8_t((block[kMarkAt] & ~kMarkMask) | kMark);
    block[kRulesAt] = uint8_t(kRulesMark | (rules.two_wheels ? 1 : 0) | (rules.hydraulics ? 2 : 0) | (rules.shifting ? 4 : 0));
}

inline Rules Read(const uint8_t* block) {
    if ((block[kMarkAt] & kMarkMask) != kMark || (block[kRulesAt] & kRulesMask) != kRulesMark) return kEverything;
    const uint8_t bits = block[kRulesAt];
    return {(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0};
}

// The same rules in the list of rooms: a session context of the host's, which the relay hands on as it is.
inline constexpr uint32_t kRoomContext = 0x00525221;
inline constexpr uint32_t kRoomMark = 0x5A00, kRoomRules = 7;

inline constexpr uint32_t RoomValue(uint8_t bits) { return kRoomMark | (bits & kRoomRules); }
// False for a value that is not one of ours.
inline constexpr bool FromRoomValue(uint32_t value, Rules* rules) {
    if ((value & ~kRoomRules) != kRoomMark) return false;
    *rules = {(value & 1) != 0, (value & 2) != 0, (value & 4) != 0};
    return true;
}

// The engine gives extra torque for a moment after every gear change, and the game refills it whole each time, so going
// down and up a gear over and over keeps it on. Here a refill has to be earned: by a gear higher than any since the last
// slow-down, or by slowing down. A run through the gears and the way out of a corner get what they always got.
class BoostGate {
public:
    static constexpr float kSlowed = 0.9f;      // of the best speed since the last refill
    static constexpr float kStanding = 5.0f;    // m/s: a launch is always free

    void Reset() { *this = BoostGate{}; }

    // Every step of the car, before the game's own.
    void Step(float speed, float throttle, int gear) {
        if (coasting_ && throttle > 0.0f) {
            coasting_ = false;
            Spend(speed, gear);
        }
        best_ = std::max(best_, speed);
        if (speed < kStanding || speed < best_ * kSlowed) earned_ = true;
    }

    // The game refills after a gear change.
    bool GearChange(float speed, int gear) {
        if (!earned_ && gear <= top_) return false;
        Spend(speed, gear);
        return true;
    }

    // The game refills on every step with the throttle closed: it is spent once the throttle opens.
    bool Coast() {
        if (!earned_) return false;
        coasting_ = true;
        return true;
    }

private:
    void Spend(float speed, int gear) {
        top_ = gear;
        best_ = speed;
        earned_ = speed < kStanding;
    }

    float best_ = 0.0f;
    int top_ = 0;
    bool earned_ = true;
    bool coasting_ = false;
};

}  // namespace larecomp::race_rules
