// Start grid places for the racers a race has none for.
//
// How the game does it (IDB + the race scripts):
//   The race object keeps two start grids (+3200 and +3472, one per team), each 16
//   places of x, y, z and heading and the number 16 behind them. The race's script
//   writes them one by one (RaceGrid_SetPosition, sub_82264590, which moves a place to
//   the ground) with a fixed list of 16 places or, in 218 of the scripts, 8. Each
//   player's place is the attribute GridIndex, numbered per team over the whole
//   session (sub_82292508), and RaceGrid_GetPosition (sub_822646C8) reads the place
//   with no check: past the 16th it returns the other grid, and past what the script
//   wrote whatever was in memory.
//   A race made in the race editor fills its grid in sub_82293488, one place per
//   racer out of a list with 8.
//
// Here a place the script did not write is made from those it did, by the rule in
// race_grid_rule.h, when it is first asked for. A new place must have ground at about
// the height of its neighbour and nothing between the two.

#include "race_data_extra.h"
#include "race_grid_rule.h"

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <array>
#include <cstring>
#include <unordered_map>

#include "larecomp_guest.h"
#include "larecomp_log.h"

REX_EXTERN(__imp__rex_sub_82264580);
REX_EXTERN(__imp__rex_sub_82264590);
REX_EXTERN(__imp__sub_822646C8);
REX_EXTERN(__imp__rex_sub_82574418);

namespace {

using namespace race_data_extra;
using race_grid::Place;

constexpr int kEditorPlaces = 8;             // sub_82251780 makes this many
constexpr uint32_t kLevelPtr = 0x828DA464u;  // the physics level the grid's own probe uses
constexpr float kProbeUp = 5.0f, kProbeDown = 5.0f;  // of sub_82264590
constexpr float kMostRise = 2.0f;            // height between two neighbours
constexpr float kLeastUp = 0.7f;             // the ground's normal, y
constexpr float kBumper = 0.8f;              // height of the line between two neighbours

struct Grid {
    uint32_t written = 0;  // bit per place the script wrote
    bool made = false;     // the others are made
    std::array<Place, kMaxRacers> places{};
};

// The grids are written and read by the scripts, on the game's main thread.
std::unordered_map<uint32_t, Grid> g_grids;
uint32_t g_scratch = 0;  // guest: a segment (32) and a probe's result (96)

uint32_t Rd32(uint32_t a) {
    uint32_t v;
    std::memcpy(&v, larecomp::guest::Membase() + a, 4);
    return __builtin_bswap32(v);
}
float RdF(uint32_t a) {
    const uint32_t v = Rd32(a);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}
void WrF(uint32_t a, float f) {
    uint32_t v;
    std::memcpy(&v, &f, 4);
    v = __builtin_bswap32(v);
    std::memcpy(larecomp::guest::Membase() + a, &v, 4);
}

struct Hit {
    float y = 0, up = 0;
};

// The first thing between two points in the world, by the probe the game's grid uses.
bool Probe(const Place& a, float a_up, const Place& b, float b_up, Hit* hit) {
    const uint32_t level = Rd32(kLevelPtr);
    if (!level) return false;
    if (!g_scratch) {
        auto* memory = larecomp::guest::AddressSpace();
        g_scratch = memory ? memory->SystemHeapAlloc(128, 0x10) : 0;
        if (!g_scratch) return false;
    }
    const float segment[8] = {a.x, a.y + a_up, a.z, 0, b.x, b.y + b_up, b.z, 0};
    for (uint32_t i = 0; i < 8; ++i) WrF(g_scratch + 4 * i, segment[i]);
    const uint32_t result = g_scratch + 32;
    uint8_t* base = larecomp::guest::Membase();
    std::memset(base + result, 0, 96);
    base[result + 76] = 0xFF;  // component: none
    base[result + 77] = 0xFF;
    const uint32_t found = larecomp::guest::Call<uint32_t>(__imp__rex_sub_82574418, level, g_scratch, result, 0u,
                                                           0x800u, 0xFFFFFFFFu, 4u, 1u, 0u);
    if (!(found & 0xFF)) return false;
    if (hit) *hit = {RdF(result + 20), RdF(result + 36)};
    return true;
}

bool Fits(const Place& from, Place& place) {
    place.y = from.y;
    Hit ground;
    if (!Probe(place, kProbeUp, place, -kProbeDown, &ground)) return false;
    if (ground.up < kLeastUp || std::fabs(ground.y - from.y) > kMostRise) return false;
    place.y = ground.y;
    return !Probe(from, kBumper, place, kBumper, nullptr);
}

void Make(uint32_t address, Grid& grid) {
    grid.made = true;
    std::vector<Place> written;
    for (int i = 0; i < kMaxRacers; ++i)
        if (grid.written & (1u << i)) written.push_back(grid.places[size_t(i)]);
    const std::vector<Place> all = race_grid::Extend(written, kMaxRacers, Fits);
    size_t next = written.size();
    for (int i = 0; i < kMaxRacers && next < all.size(); ++i)
        if (!(grid.written & (1u << i))) grid.places[size_t(i)] = all[next++];
    LARECOMP_APP_INFO("[race-grid] {:08X}: the race sets {} places, {} more made behind them", address,
                      written.size(), all.size() - written.size());
}

}  // namespace

// Constructor of a grid.
extern "C" REX_FUNC(rex_sub_82264580) {
    g_grids.erase(ctx.r3.u32);
    __imp__rex_sub_82264580(ctx, base);
}

// RaceGrid_SetPosition: (grid, place, position), f1 = heading.
extern "C" REX_FUNC(rex_sub_82264590) {
    const uint32_t address = ctx.r3.u32;
    const int32_t index = ctx.r4.s32;
    if (index < 0 || index >= kMaxRacers) return;
    const uint32_t position = ctx.r5.u32;
    const float heading = float(ctx.f1.f64);
    if (index < kGameRacers) {
        __imp__rex_sub_82264590(ctx, base);
        const uint32_t at = address + 16 * uint32_t(index);
        Grid& grid = g_grids[address];
        grid.places[size_t(index)] = {RdF(at), RdF(at + 4), RdF(at + 8), RdF(at + 12)};
        grid.written |= 1u << index;
        grid.made = false;
        return;
    }
    Place place{RdF(position), RdF(position + 4), RdF(position + 8), heading};
    Hit ground;
    if (Probe(place, kProbeUp, place, -kProbeDown, &ground)) place.y = ground.y;
    Grid& grid = g_grids[address];
    grid.places[size_t(index)] = place;
    grid.written |= 1u << index;
    grid.made = false;
}

// RaceGrid_GetPosition: (grid, place, position out, heading out).
extern "C" REX_FUNC(sub_822646C8) {
    const int32_t index = ctx.r4.s32;
    const auto it = g_grids.find(ctx.r3.u32);
    if (it == g_grids.end() || it->second.written == 0 || index < 0 || index >= kMaxRacers ||
        (index < kGameRacers && (it->second.written & (1u << index))))
        return __imp__sub_822646C8(ctx, base);
    const uint32_t position = ctx.r5.u32 & ~15u, heading = ctx.r6.u32;
    Grid& grid = it->second;
    if (!grid.made && !(grid.written & (1u << index))) Make(it->first, grid);
    const Place& place = grid.places[size_t(index)];
    WrF(position, place.x);
    WrF(position + 4, place.y);
    WrF(position + 8, place.z);
    WrF(position + 12, place.heading);
    WrF(heading, place.heading);
}

// In sub_82293488 after `lwz r29,3088(r31)`: r29 = the racers of a race from the race
// editor, one place each. Only the places there are; the rest are made like any other.
void RaceGrid_EditorCount(PPCRegister& r29) {
    if (r29.s32 > kEditorPlaces) r29.u64 = uint64_t(kEditorPlaces);
}

#else
#include <rex/ppc/context.h>
void RaceGrid_EditorCount(PPCRegister&) {}
#endif
