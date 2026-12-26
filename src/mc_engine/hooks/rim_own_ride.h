#pragma once
//
// Rate My Ride builds the player's own car by writing it to the online bitstream and reading that back over
// a copy of the car, and the garage can then save what is on screen. The stream has one byte for the rim, so
// a wheel past 254 goes into it as "the car's own" (rim_index.cpp) and the copy came out with stock wheels.
// Apart from the hook so that rim_own_ride_test.cpp can run the rule without the game.
//
#include <cstdint>

namespace rim_index {

// Offsets from the customization block (CarConfig+0x40): the high byte of an extended rim index, the mark
// that says it is in use, and the low byte.
inline constexpr uint32_t kHigh = 0x802;
inline constexpr uint32_t kMarkByte = 0x803;
inline constexpr uint32_t kLow = 0x804;
inline constexpr uint8_t kMark = 0xB1;
inline constexpr uint8_t kByName = 0xFF;

// `block` has just been read from a stream made of the car whose block is `own`. Gives it that car's wheel
// back where the stream could not carry it; returns whether it did. Every other wheel crossed unchanged.
inline bool KeepOwnRim(uint8_t* block, const uint8_t* own) {
    if (own[kMarkByte] != kMark || block[kLow] != kByName) return false;
    block[kHigh] = own[kHigh];
    block[kMarkByte] = own[kMarkByte];
    block[kLow] = own[kLow];
    return true;
}

}  // namespace rim_index
