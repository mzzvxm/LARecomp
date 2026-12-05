#pragma once
//
// Moving parts a mod's car declares in data (models/<mod>/rigs/<car>.toml): bones of the car's own body
// skeleton hinged, spun or scaled by what the car is doing. See mod_rig.cpp for the file format.

#include <cstdint>

namespace mc::modrig {

// After sub_8235CA60 (game thread) copied a car's pose to its render copy: poses the rigged bones there.
// Does nothing for a car no rig file names.
void PoseCar(uint32_t vehicle, uint8_t* base);

}  // namespace mc::modrig
