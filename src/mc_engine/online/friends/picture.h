// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "friends.h"

namespace larecomp::friends {

inline Picture MakePicture(const std::vector<uint8_t>& rgba, int w, int h) {
    // The middle square, each pixel the average of what it covers.
    const int side = std::min(w, h), left = (w - side) / 2, top = (h - side) / 2;
    const int out = int(kPictureSide);
    std::vector<uint8_t> pixels(kPictureBytes);
    for (int y = 0; y < out; ++y)
        for (int x = 0; x < out; ++x) {
            const int x0 = left + x * side / out, x1 = std::max(x0 + 1, left + (x + 1) * side / out);
            const int y0 = top + y * side / out, y1 = std::max(y0 + 1, top + (y + 1) * side / out);
            uint32_t sum[3] = {}, n = 0;
            for (int sy = y0; sy < y1; ++sy)
                for (int sx = x0; sx < x1; ++sx, ++n)
                    for (int c = 0; c < 3; ++c) {
                        // Composite on black before averaging.
                        const auto* p = rgba.data() + (size_t(sy) * w + sx) * 4;
                        sum[c] += (p[c] * p[3] + 127) / 255;
                    }
            const uint16_t v = uint16_t((sum[0] / n >> 3) << 11 | (sum[1] / n >> 2) << 5 | (sum[2] / n >> 3));
            pixels[(y * out + x) * 2] = uint8_t(v);
            pixels[(y * out + x) * 2 + 1] = uint8_t(v >> 8);
        }
    return {PictureHash(pixels.data(), pixels.size()), std::move(pixels)};
}

}  // namespace larecomp::friends
