#pragma once
//
// A clock in whole milliseconds that is advanced once a frame by a frame time with a fraction
// (hooks/timer_precision.cpp). Pure: timer_carry_test.cpp compiles it alone.
//
#include <cmath>
#include <cstdint>

namespace mc {

// The fraction the whole milliseconds leave out, kept for the next frame. It belongs to the
// value the clock was left at: a clock that holds another value was set by the game, and it
// starts without a fraction. The same frame times from the same set value then give the same
// clock, whatever ran before.
struct WholeMsCarry {
    double carry = 0.0;
    int32_t left_at = 0;  // the clock after the last add

    // `clock` is the clock before the add, `ms` the frame time. Returns the whole
    // milliseconds to add.
    double Take(int32_t clock, double ms) {
        if (clock != left_at) carry = 0.0;
        const double total = ms + carry;
        if (!std::isfinite(total) || std::fabs(total) > 1.0e9) {
            carry = 0.0;
            left_at = clock;
            return ms;
        }
        const double whole = std::trunc(total);
        carry = total - whole;
        left_at = static_cast<int32_t>(static_cast<uint32_t>(clock) + static_cast<uint32_t>(static_cast<int32_t>(whole)));
        return whole;
    }
};

}  // namespace mc
