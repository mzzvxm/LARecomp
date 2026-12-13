#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>

namespace mc::cinematic::capture::visual {

// The two GPU readbacks are RGBA16F; the stream carries input RGB followed by
// output RGB. Pack one row at a time so neither source needs to be repacked in
// place, and reject short or differently sized rows before writing anything.
inline bool PackToneCurveRow(std::span<const uint8_t> input, std::span<const uint8_t> output,
                             std::span<uint8_t> destination, size_t pixels) {
    constexpr size_t kSourcePixel = 8;
    constexpr size_t kRgb = 6;
    constexpr size_t kPairPixel = 2 * kRgb;
    if (pixels > input.size() / kSourcePixel || pixels > output.size() / kSourcePixel ||
        pixels > destination.size() / kPairPixel) return false;
    for (size_t x = 0; x < pixels; ++x) {
        std::copy_n(input.data() + x * kSourcePixel, kRgb, destination.data() + x * kPairPixel);
        std::copy_n(output.data() + x * kSourcePixel, kRgb, destination.data() + x * kPairPixel + kRgb);
    }
    return true;
}

}  // namespace mc::cinematic::capture::visual
