#pragma once

#include <cmath>

namespace mc {
// Above optimum slip, test whether the tread would reach the static
// deflection limit within one reference physics step. Integrate only the
// actual displacement. Both distances are signed along the wheel.
inline bool ReachesSlidingLimit(double remaining, double displacement, double dt) {
    constexpr double reference = 1.0 / 60.0;
    if (!(dt > 0 && dt < reference - 1e-7)) return false;
    return std::abs(displacement) * reference > std::abs(remaining) * dt;
}
}
