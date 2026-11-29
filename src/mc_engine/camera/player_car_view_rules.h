#pragma once

#include <array>
#include <cmath>
#include <limits>

#include "gpu/gi_cabin_rules.h"

namespace mc::final_camera {

using CarPoint = std::array<float, 3>;

// Height of a chassis face at this point in the car's horizontal plane.
inline float ChassisFaceHeight(const CarPoint& eye, const CarPoint& a, const CarPoint& b, const CarPoint& c) {
    const float bx = b[0] - a[0], bz = b[2] - a[2];
    const float cx = c[0] - a[0], cz = c[2] - a[2];
    const float x = eye[0] - a[0], z = eye[2] - a[2];
    const float area = bx * cz - cx * bz;
    constexpr float kNoFace = -std::numeric_limits<float>::infinity();
    if (std::abs(area) < 1e-6f) return kNoFace;
    const float u = (x * cz - cx * z) / area;
    const float v = (bx * z - x * bz) / area;
    if (!(u >= 0.0f && v >= 0.0f && u + v <= 1.0f)) return kNoFace;
    return a[1] + u * (b[1] - a[1]) + v * (c[1] - a[1]);
}

inline bool IsUnderCabinRoof(const CarPoint& eye, double chassis_top, float surface) {
    // The roof and glass are the high part of the chassis hull. Low faces
    // over the hood and trunk do not enclose the cabin.
    constexpr float kRoofBand = 0.35f;
    return std::isfinite(surface) && eye[1] < surface && surface >= chassis_top - kRoofBand;
}

}  // namespace mc::final_camera
