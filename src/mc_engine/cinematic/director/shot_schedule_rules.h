#pragma once

#include <algorithm>
#include <cmath>
#include <span>

#include "still_name.h"

namespace mc::cinematic::director::shot_schedule {

enum class Error { kNone, kRange, kFilenameCollision, kStepCollision };

// The command sorts the times and checks the fixed step before this call.
inline Error ValidateSortedTimes(std::span<const double> times, double start, double step) {
    constexpr double kInt64Limit = 0x1p63;
    long long previous_ms = -1;
    double previous_step = 0.0;
    for (const double time : times) {
        // The trigger uses the nearest update, with midpoint ties going to the
        // earlier one. A schedule cannot capture before the next update.
        const double index = std::ceil((time - start) / step - 0.5);
        if (!(time * 1000.0 >= 0.0 && time * 1000.0 < kInt64Limit && index >= -kInt64Limit && index < kInt64Limit)) {
            return Error::kRange;
        }
        const double capture_step = std::max(1.0, index);
        const long long milliseconds = ScheduledStillMilliseconds(time);
        if (milliseconds == previous_ms) return Error::kFilenameCollision;
        if (capture_step == previous_step) return Error::kStepCollision;
        previous_ms = milliseconds;
        previous_step = capture_step;
    }
    return Error::kNone;
}

}  // namespace mc::cinematic::director::shot_schedule
