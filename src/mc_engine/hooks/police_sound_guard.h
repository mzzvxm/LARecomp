#pragma once
// ===========================================================================
// The guard of the sound the game plays from the lead police car of a pursuit (sub_826FDA48; hooks/vehicle.cpp, larecomp_config.toml).
// Pure: no guest, no SDK; police_sound_guard_test.cpp checks it.
// ===========================================================================
// sub_826FDA48 reads the car's vehicle instance at car+0x30 and hands the instance's word at +0x10 to the sound call, testing neither. A police
// car can be in a pursuit with no instance (the instance is built and released apart from the car), and the first read then lands at guest
// address 0x10 and crashes the game. The game's other sound calls for a police car (sub_8270C5C0, sub_8270C768) test both words and skip the
// sound when either is 0. This guard does the same.
// ===========================================================================

#include <cstdint>

namespace mcla::hooks {

inline constexpr uint32_t kVehicleInstanceSoundOffset = 16;  // the instance's word the sound call is given
inline constexpr uint32_t kGuestLowestPointer = 0x10000u;    // the guest's first 64 KB are never mapped: a pointer below it is none

// Whether the car with this vehicle instance (a guest address) has nothing to play the sound from. `base` is the host base of the guest
// memory; it is read only when the instance looks like a pointer.
inline bool PoliceCarHasNoSoundSource(const uint8_t* base, uint32_t instance) {
  if (base == nullptr || instance < kGuestLowestPointer ||
      uint64_t(instance) + kVehicleInstanceSoundOffset + 4u > 0x100000000ull) {
    return true;
  }
  const uint8_t* p = base + instance + kVehicleInstanceSoundOffset;  // big-endian u32
  return (p[0] | p[1] | p[2] | p[3]) == 0;
}

}  // namespace mcla::hooks
