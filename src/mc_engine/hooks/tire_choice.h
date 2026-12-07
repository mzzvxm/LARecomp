#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// The tires mods add beside the two the game ships, and the one each car wears.
//
// A car stores a 16-bit hash of the tire's catalog name, not its position in the
// catalog, so installing or removing another mod never changes which tire a car
// asks for. A car whose tire is not installed wears the regular one and keeps
// its choice.
namespace larecomp::tire_choice {

// The last two bytes of the 64 byte part block (CarConfig+0x860..0x89F): 55 part
// variants and a few flags. No field of the game's uses them. The constructor
// zeroes the block, and the config copy and the bitstream carry it whole, so the
// choice follows the car without a hook of its own. High byte first.
inline constexpr uint32_t kConfigOffset = 0x89E;
inline constexpr uint32_t kBlockOffset = kConfigOffset - 0x40;
inline constexpr uint32_t kTireChangedBit = 0x10000;
inline constexpr uint16_t kRegular = 0;

struct Tire {
    uint16_t key;       // what a car stores
    uint32_t id;        // index in the tire catalog of this run
    std::string label;  // what the garage shows
};

// Never kRegular.
uint16_t Key(std::string_view name);

// The name the garage shows for a tire; without one it is made from the
// catalog name.
void SetLabel(std::string_view name, std::string_view label);

// The car tires mods added, in catalog order. Empty until the game has read its
// wheel lists, and when no mod adds a tire.
std::vector<Tire> Installed(const uint8_t* base);

}  // namespace larecomp::tire_choice
