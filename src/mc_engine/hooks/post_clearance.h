#pragma once

#include <algorithm>
#include <cmath>

namespace mcla::hooks {

struct Axis {
    float x, y, z;

    float Dot(Axis v) const { return x * v.x + y * v.y + z * v.z; }
};

struct VerticalProjection {
    Axis weights;
    float origin;

    float CapsuleTop(Axis center, Axis up, float radius, float halfHeight) const {
        return origin + weights.Dot(center) + std::abs(weights.Dot(up)) * (halfHeight - radius) + radius;
    }

    // Pick the lowest corner after rotation, including pitch and roll.
    float BoxBottom(Axis lo, Axis hi) const {
        return origin + std::min(weights.x * lo.x, weights.x * hi.x)
                      + std::min(weights.y * lo.y, weights.y * hi.y)
                      + std::min(weights.z * lo.z, weights.z * hi.z);
    }
};

inline bool ClearsPost(float bottom, float top) {
    return std::isfinite(bottom) && std::isfinite(top) && bottom > top;
}

}  // namespace mcla::hooks
