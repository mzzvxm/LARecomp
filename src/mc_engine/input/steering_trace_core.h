#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace mc::steering_trace {
struct Sample {
    float step = 0, before = 0, encoded_input = 0, decoded = 0, after = 0;
    bool has_ramp = false, has_roundtrip = false, has_after = false;
};
struct Summary {
    uint64_t updates = 0, quantized = 0, discarded = 0, fully_discarded = 0;
    float max_quantization = 0, max_discarded = 0, min_step = 0, max_step = 0;
    void Add(const Sample& s) {
        ++updates;
        if (updates == 1) min_step = max_step = s.step;
        else { min_step = std::min(min_step, s.step); max_step = std::max(max_step, s.step); }
        if (s.has_roundtrip && s.encoded_input != s.decoded) {
            ++quantized;
            max_quantization = std::max(max_quantization, std::fabs(s.encoded_input - s.decoded));
        }
        const float increment = s.encoded_input - s.before;
        const float removed = s.encoded_input - s.after;
        if (s.has_ramp && s.has_roundtrip && s.has_after && increment != 0 && increment * removed > 0) {
            ++discarded;
            if (s.after == s.before) ++fully_discarded;
            max_discarded = std::max(max_discarded, std::min(std::fabs(increment), std::fabs(removed)));
        }
    }
};
struct Gate {
    std::atomic<bool> enabled{false};
    bool Enabled() const { return enabled.load(std::memory_order_acquire); }
};
}
