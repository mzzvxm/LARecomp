#pragma once

// Moves the four wheels of a car sideways along their axles (the garage's TIRE
// OFFSET). Only the drawn matrices change. No game and no SDK needed here, so
// the test builds alone.

#include <cmath>
#include <cstdint>

#include "wheel_matrices.h"

namespace wheel_matrices {

// Shifts one block of four wheel matrices. front/rear are the raw notch values.
inline void ShiftBlock(uint8_t* base, uint32_t model, const WheelBlock& block,
                       int front, int rear, float step) {
    uint32_t row0_ea[kNumWheels];
    uint32_t row3_ea[kNumWheels];
    Vec3 axis[kNumWheels];
    Vec3 pos[kNumWheels];
    bool valid[kNumWheels];

    Vec3 centre{0.0f, 0.0f, 0.0f};
    int count = 0;

    for (int i = 0; i < kNumWheels; ++i) {
        const uint32_t m = model + block.base + block.stride * uint32_t(i);
        row0_ea[i] = m + kMatrixRow0;
        row3_ea[i] = m + kMatrixRow3;
        axis[i] = ReadVec3(base, row0_ea[i]);
        pos[i] = ReadVec3(base, row3_ea[i]);

        // A bike leaves the unused wheel slots untouched, so only count the
        // ones that hold a usable transform.
        valid[i] = Finite(axis[i]) && Finite(pos[i]) && Dot(axis[i], axis[i]) > 1e-12f;
        if (valid[i]) {
            centre.x += pos[i].x;
            centre.y += pos[i].y;
            centre.z += pos[i].z;
            ++count;
        }
    }

    if (count < 2) return;
    centre.x /= float(count);
    centre.y /= float(count);
    centre.z /= float(count);

    for (int i = 0; i < kNumWheels; ++i) {
        if (!valid[i]) continue;

        const int notches = (i < 2) ? front : rear;
        if (!notches) continue;

        const float len = std::sqrt(Dot(axis[i], axis[i]));
        if (!(len > 1e-6f)) continue;

        // Outward is away from the other wheel of the same axle. Seen from the
        // middle of the car, a front wheel lies more ahead than to the side, and
        // its axle pointed "inward" once it was steered past about 27 degrees.
        const Vec3& from = valid[i ^ 1] ? pos[i ^ 1] : centre;
        const Vec3 outward{pos[i].x - from.x, pos[i].y - from.y, pos[i].z - from.z};
        const float sign = (Dot(axis[i], outward) >= 0.0f) ? 1.0f : -1.0f;
        const float amount = float(notches) * step * sign / len;

        WriteBEFloat(base, row3_ea[i] + 0, pos[i].x + axis[i].x * amount);
        WriteBEFloat(base, row3_ea[i] + 4, pos[i].y + axis[i].y * amount);
        WriteBEFloat(base, row3_ea[i] + 8, pos[i].z + axis[i].z * amount);
    }
}

}  // namespace wheel_matrices
