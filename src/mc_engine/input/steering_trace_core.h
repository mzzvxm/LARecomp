#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace mc::steering_trace {
struct Sample {
    float step = 0, before = 0, encoded_input = 0, decoded = 0;
    bool has_ramp = false, has_roundtrip = false;
};
struct Summary {
    uint64_t updates = 0, lost = 0, fully_lost = 0;
    float max_lost = 0, min_step = 0, max_step = 0;
    void Add(const Sample& s) {
        ++updates;
        if (updates == 1) min_step = max_step = s.step;
        else { min_step = std::min(min_step, s.step); max_step = std::max(max_step, s.step); }
        const float increment = s.encoded_input - s.before;
        const float removed = s.encoded_input - s.decoded;
        if (s.has_ramp && s.has_roundtrip && increment != 0 && increment * removed > 0) {
            ++lost;
            if (s.decoded == s.before) ++fully_lost;
            max_lost = std::max(max_lost, std::min(std::fabs(increment), std::fabs(removed)));
        }
    }
};
struct Gate {
    std::atomic<bool> enabled{false};
    bool Enabled() const { return enabled.load(std::memory_order_acquire); }
};
}
