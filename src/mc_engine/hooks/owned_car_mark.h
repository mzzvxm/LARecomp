#pragma once
//
// The word at +8100 of a CarConfig says the record is one of the player's cars. The garage writes the car on
// screen back to its owned slot only while it is set, so that a car which is not the player's cannot replace
// one that is; with it clear, leaving the garage reloads the slot and the paint and parts chosen there are
// gone. The game sets it when it gives the player a car. A save written by something else can hold an owned
// car without it. Apart from owned_cars.cpp so that owned_car_mark_test.cpp can run the rule without the game.
//
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace owned_cars {

inline constexpr uint32_t kCarOwnedMark = 8100;  // big-endian word in a CarConfig

// `cars` is owned slot 0 and `count` the number of owned cars: nothing at or past it is read. `known` is given
// a slot's model name (at most 32 bytes, at +`name_offset`) and says whether the game has such a car. Sets
// the word to 1 where it is 0 and the model is known; returns how many were set.
template <class Known>
uint32_t MarkOwnedCars(uint8_t* cars, uint32_t count, uint32_t car_size, uint32_t name_offset, Known known) {
    uint32_t marked = 0;
    for (uint32_t slot = 0; slot < count; ++slot) {
        uint8_t* car = cars + static_cast<size_t>(slot) * car_size;
        uint32_t mark = 0;
        std::memcpy(&mark, car + kCarOwnedMark, sizeof(mark));
        if (mark || !known(reinterpret_cast<const char*>(car + name_offset))) continue;
        car[kCarOwnedMark + 3] = 1;
        ++marked;
    }
    return marked;
}

}  // namespace owned_cars
