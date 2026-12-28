#pragma once

#include <cstdint>

namespace rex::kernel {
class GuestAddressSpace;
}

namespace larecomp::car_state {

// While the game's physics are in force: puts back damage, ability charges, speed and cheats that another program changed in
// memory (car_state_watch.cpp). Game thread, before an update of the car being driven.
void Check(rex::kernel::GuestAddressSpace* memory, uint32_t car);

// The rule went out of force, or another car is driven.
void Forget();

}  // namespace larecomp::car_state
