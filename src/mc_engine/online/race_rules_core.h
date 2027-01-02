#pragma once
// The rules of an online race a host can set: what they are and how they travel.
// No game in here (race_rules_test.cpp); race_rules.cpp has the hooks.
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

}  // namespace larecomp::race_rules
