// Check of the water buoyancy sample grid (water_grid.h). A program of its own: it needs no ReXGlue, no
// guest and no game, and exits 0 when every check holds.
//
//   clang++ -std=c++20 -O1 -Wall -Wextra -I src/mc_engine/hooks src/mc_engine/hooks/water_grid_test.cpp -o water_grid_test
//   ./water_grid_test
//
// What it pins down: the order of the 64 points (x with the outer index, y the middle, z the inner), the
// corners landing on the box, the thirds in between, and the boxes that are refused: one still holding the
// allocator's 0xCDCDCDCD fill, one partly filled, one with NaN, one with min above max.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "water_grid.h"

using namespace mcla::water;

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAIL %s\n", what);
    }
}

bool Near(float a, float b) { return std::fabs(a - b) <= 1e-5f; }

float FromBits(uint32_t bits) {
    float f;
    std::memcpy(&f, &bits, sizeof f);
    return f;
}

}  // namespace

int main() {
    // A car's bound box as read in the game (21/12/2026, the player's car).
    const float lo[3] = {-0.985174f, 0.290727f, -2.44042f};
    const float hi[3] = {0.985174f, 1.38748f, 2.35423f};
    Check(UsableBox(lo, hi), "a real car box is usable");

    const Grid g = BuildGrid(lo, hi);
    Check(Near(g[0].x, lo[0]) && Near(g[0].y, lo[1]) && Near(g[0].z, lo[2]), "point 0 is the min corner");
    Check(Near(g[63].x, hi[0]) && Near(g[63].y, hi[1]) && Near(g[63].z, hi[2]), "point 63 is the max corner");
    Check(Near(g[3].z, hi[2]) && Near(g[3].x, lo[0]) && Near(g[3].y, lo[1]), "the inner index walks z");
    Check(Near(g[12].y, hi[1]) && Near(g[12].x, lo[0]) && Near(g[12].z, lo[2]), "the middle index walks y");
    Check(Near(g[48].x, hi[0]) && Near(g[48].y, lo[1]) && Near(g[48].z, lo[2]), "the outer index walks x");
    Check(Near(g[1].z, lo[2] + (hi[2] - lo[2]) / 3.0f), "z steps in thirds");
    Check(Near(g[16].x, lo[0] + (hi[0] - lo[0]) / 3.0f), "x steps in thirds");
    bool inside = true;
    for (const Point& p : g) {
        inside = inside && p.x >= lo[0] - 1e-5f && p.x <= hi[0] + 1e-5f && p.y >= lo[1] - 1e-5f &&
                 p.y <= hi[1] + 1e-5f && p.z >= lo[2] - 1e-5f && p.z <= hi[2] + 1e-5f;
    }
    Check(inside, "every point is inside the box");

    const float cd = FromBits(0xCDCDCDCDu);
    const float fill[3] = {cd, cd, cd};
    Check(!UsableBox(fill, fill), "a bound still holding 0xCDCDCDCD is refused");
    const float half_lo[3] = {-0.890001f, cd, cd};
    Check(!UsableBox(half_lo, fill), "a bound filled in part is refused");
    const float nan_lo[3] = {NAN, 0.0f, 0.0f};
    Check(!UsableBox(nan_lo, hi), "a NaN coordinate is refused");
    Check(!UsableBox(hi, lo), "min above max is refused");
    const float flat[3] = {0.0f, 0.0f, 0.0f};
    Check(UsableBox(flat, flat), "an empty box at the origin is usable");

    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
