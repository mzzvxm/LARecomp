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

// The suspension box can extend well below the tyres. For an upright car
// crossing a different level, use the car's ground reference, extending
// its plane to the post as the car runs downhill past it.
inline bool PassesAbovePost(float bottom, float top, float ground, Axis toPost, Axis up) {
    if (ClearsPost(bottom, top)) return true;
    // Keep the ordinary response on grades up to 1:1. A post on the
    // same grade can't start farther down than it is across.
    const float across2 = toPost.x * toPost.x + toPost.z * toPost.z;
    if (!(up.y > 0.707107f && toPost.y < 0 && toPost.y * toPost.y > across2)) return false;
    const float rise = -(up.x * toPost.x + up.z * toPost.z) / up.y;
    return std::isfinite(rise) && ClearsPost(ground + std::max(0.0f, rise), top);
}

}  // namespace mcla::hooks
