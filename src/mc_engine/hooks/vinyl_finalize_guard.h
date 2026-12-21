#pragma once
// The game's clock counter can be reset to zero while the vinyl finalize is
// waiting (rex_sub_821BD8C0 zeros the object's +44/+48 counters).  The
// finalize waits for the counter to reach the value stamped in wa+1712 plus
// six updates; after a reset the counter is below that stamp and the wait
// would last until the new clock reaches the old stamp again.  When the
// counter is below the stamp, re-stamp the wait at the current tick so the
// game's own six-tick wait starts again from the reset.

#include <cstdint>

namespace mc::vinyl_finalize {

struct Result {
    bool restamp = false;
    uint32_t target = 0;
};

inline Result Step(uint32_t now_tick, uint32_t target, bool async_busy, bool enabled) {
    Result out{};
    if (!enabled || async_busy) return out;
    if (static_cast<int32_t>(now_tick - target) < 0) {
        out.restamp = true;
        out.target = now_tick;
    }
    return out;
}

}  // namespace mc::vinyl_finalize
