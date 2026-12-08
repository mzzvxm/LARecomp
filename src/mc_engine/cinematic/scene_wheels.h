#pragma once

#include <array>
#include <cmath>
#include <cstdint>

namespace mc::cinematic::scene_wheels {

// mcVehicle's wheel list and the fields used by the wheel physics update.
inline constexpr uint32_t kList = 400, kCount = 20, kEntries = 24;
inline constexpr uint32_t kOwner = 8, kGroundSpeed = 296, kAngle = 476, kAngularSpeed = 552;

// Check the whole axle set before writing. A moving or partially streamed car keeps its physics state.
template <class Word, class Float, class Write>
unsigned Reset(uint32_t vehicle, bool held, Word word, Float read, Write write) {
    const uint32_t list = word(vehicle + kList);
    const uint32_t count = list ? word(list + kCount) : 0;
    std::array<uint32_t, 4> wheels{};
    if (!count || count > wheels.size()) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t wheel = word(list + kEntries + i * 4);
        if (!wheel || word(wheel + kOwner) != vehicle) return 0;
        const auto angle = read(wheel + kAngle);
        const auto speed = read(wheel + kAngularSpeed);
        const auto ground = read(wheel + kGroundSpeed);
        if (!angle || !speed || !ground || (!held && !(std::abs(*ground) <= 0.1f))) return 0;
        wheels[i] = wheel;
    }
    for (uint32_t i = 0; i < count; ++i) {
        write(wheels[i] + kAngle);
        write(wheels[i] + kAngularSpeed);
    }
    return count;
}

}  // namespace mc::cinematic::scene_wheels
