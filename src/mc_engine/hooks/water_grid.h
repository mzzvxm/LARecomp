#pragma once
//
// The sample grid of a car's water buoyancy (rage::vehFluid, mcCarFluid at car+0xC), as the game's
// sub_82562AB0 builds it from the car's bound box: 4 x 4 x 4 points, x stepping with the outer index,
// y with the middle one, z with the inner one, each in thirds of the box. Point (i, j, k) is number
// 16 * i + 4 * j + k. Only x, y and z are written; the game ignores w.
//
// Pure: no guest memory, no ReXGlue.

#include <array>
#include <cmath>

namespace mcla::water {

constexpr int kGridSide = 4;
constexpr int kGridPoints = kGridSide * kGridSide * kGridSide;

struct Point {
    float x, y, z;
};

using Grid = std::array<Point, kGridPoints>;

// The box is usable when every coordinate is finite, min <= max and both are within `limit`
// (a car is a few metres across; an unfilled bound reads 0xCDCDCDCD, about -4.3e8).
inline bool UsableBox(const float lo[3], const float hi[3], float limit = 1.0e4f) {
    for (int a = 0; a < 3; ++a) {
        if (!std::isfinite(lo[a]) || !std::isfinite(hi[a]) || lo[a] > hi[a] || std::fabs(lo[a]) > limit ||
            std::fabs(hi[a]) > limit) {
            return false;
        }
    }
    return true;
}

// The same arithmetic as sub_82562AB0: x = fma((max - min) * i, 1/3, min), y likewise with j,
// z = fma(max - min, step[k], min) with the steps 0, 1/3, 2/3 and 1 the game loads from
// 0x82000ED4, 0x82007FB0, 0x820698F0 and 0x82001D14.
inline Grid BuildGrid(const float lo[3], const float hi[3]) {
    const float third = 1.0f / 3.0f;
    const float steps[kGridSide] = {0.0f, third, 2.0f / 3.0f, 1.0f};
    Grid grid{};
    int n = 0;
    for (int i = 0; i < kGridSide; ++i) {
        for (int j = 0; j < kGridSide; ++j) {
            const float x = std::fma((hi[0] - lo[0]) * float(i), third, lo[0]);
            const float y = std::fma((hi[1] - lo[1]) * float(j), third, lo[1]);
            for (int k = 0; k < kGridSide; ++k) {
                grid[n++] = Point{x, y, std::fma(hi[2] - lo[2], steps[k], lo[2])};
            }
        }
    }
    return grid;
}

}  // namespace mcla::water
