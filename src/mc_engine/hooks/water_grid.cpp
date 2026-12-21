// A car in the ocean: the buoyancy sample grid built again from the car's bound box.
//
// The water buoyancy of a car is rage::vehFluid (mcCarFluid, at car+0xC). When the car is created,
// sub_8232CFF0 builds the fluid and calls sub_82562AB0 once to fill its 64 sample points (fluid+0x30,
// 16 bytes each) from the car's bound box: owner +4 +0x1C +4 +0xC (sub_8255B9A8), +0x80, +0; box min
// at +0x20, max at +0x10. Here that bound is often not filled yet at that moment: it still holds the
// allocator's 0xCDCDCDCD (about -4.3e8), so all 64 points are the same far-away point. Each step in the
// water sub_82562788 then applies forces of ~1e12 and torques of ~1e22 through the collider, and the
// car hangs over the water shaking at hundreds of km/h with its engine screaming. By the time the car
// reaches the water the bound is right; the grid is never built again.
//
// So the grid is built again here, the same way (water_grid.h), from the bound as it is when the fluid
// runs, at the start of every buoyancy step. Points already right are left untouched, and a bound that
// is still not usable leaves the grid to the game.

#include <rex/ppc/context.h>
#include <rex/kernel/title_runtime.h>

#include <cstdint>

#include "hooks_internal.h"
#include "water_grid.h"

namespace {

constexpr uint32_t kFluidOwner = 0x8;
constexpr uint32_t kFluidGrid = 0x30;
constexpr uint32_t kGridStride = 16;
constexpr uint32_t kBoxMin = 0x20;
constexpr uint32_t kBoxMax = 0x10;

bool IsGuest(uint32_t p) { return p >= 0x10000u && p < 0xE0000000u; }

// The bound sub_8232CFF0 hands to sub_82562AB0, from the fluid's owner.
uint32_t BoundOf(const uint8_t* base, uint32_t fluid) {
    uint32_t q = ReadGuestU32(base, fluid + kFluidOwner);
    for (uint32_t off : {4u, 0x1Cu, 4u, 0xCu, 0x80u, 0u}) {
        q = IsGuest(q) ? ReadGuestU32(base, q + off) : 0;
    }
    return IsGuest(q) ? q : 0;
}

}  // namespace

// 0x82562854, in sub_82562788 after its check that the fluid is in the water and before the loop over
// the sample points. r30 = the fluid.
void Hook_WaterGridRepair(PPCRegister& r30) {
    auto* runtime = REX_RUNTIME();
    uint8_t* base = runtime ? runtime->GetMembase().GetBase() : nullptr;
    const uint32_t fluid = r30.u32;
    if (!base || !IsGuest(fluid)) return;
    const uint32_t bound = BoundOf(base, fluid);
    if (!bound) return;

    float lo[3], hi[3];
    for (int a = 0; a < 3; ++a) {
        lo[a] = ReadGuestF32(base, bound + kBoxMin + 4 * a);
        hi[a] = ReadGuestF32(base, bound + kBoxMax + 4 * a);
    }
    if (!mcla::water::UsableBox(lo, hi)) return;

    const mcla::water::Grid grid = mcla::water::BuildGrid(lo, hi);
    uint32_t at = fluid + kFluidGrid;
    for (const auto& p : grid) {
        const float want[3] = {p.x, p.y, p.z};
        for (int c = 0; c < 3; ++c) {
            if (ReadGuestF32(base, at + 4 * c) != want[c]) WriteGuestF32(base, at + 4 * c, want[c]);
        }
        at += kGridStride;
    }
}
