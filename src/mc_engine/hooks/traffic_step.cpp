// Draws the traffic cars where they are at this frame's time (traffic_step_core.h has the rule).
//
// A traffic (ambient) car is drawn by its render item: item+16 is the car and item+24 holds one block per frame buffer,
// [[item+24] + (buffer + 2) * 4], with [0x827E5640] the buffer the next draw reads. The block's root translation (+16) is where the
// model is drawn from: the body and the wheels (their bone matrices are relative to it), the lamps and the soft shadow. The traffic
// update writes it from the car's position before that update's movement. The hand-over runs after the update while the render thread
// is idle, so the root can be moved there, once, for everything that draws the car. The car itself, its collisions and the AI are
// untouched. Police, opponents and online players are vehicles and do not come this way.

#include "traffic_step.h"

#ifndef REXGLUE_HAS_XEO3_TARGET

#include <cstdint>
#include <mutex>
#include <unordered_map>

#include "mc_engine/hooks/hooks_internal.h"
#include "larecomp_guest.h"
#include "settings/larecomp_settings.h"
#include "traffic_step_core.h"

namespace {

constexpr uint32_t kAmbientMgrPtr = 0x8286D8E4;
constexpr uint32_t kRenderIndex = 0x827E5640;
constexpr uint32_t kGameClock = 0x827D7500;
constexpr uint32_t kClockStep = 8, kClockStepUnscaled = 0x58;  // the update's length after and before the time scale
constexpr uint32_t kCarSimulation = 128, kPosition = 48, kCarFlags = 500;
constexpr uint32_t kItemCar = 16, kItemBlocks = 24, kBlockRoot = 16;
constexpr uint8_t kPhysics = 0x20;

bool Plausible(uint32_t p) { return p >= 0x10000u && p < 0xE0000000u; }

struct Car {
    uint32_t item = 0;
    float at[3] = {};
    uint64_t update = 0;
};

std::mutex g_lock;
std::unordered_map<uint32_t, Car> g_cars;

// Whether there is anything to do: the fix, or the debug shift.
bool Wanted() { return larecomp::settings::mcla_traffic_step_fix.Get() || larecomp::settings::mcla_traffic_trace_lift.Get() > 0.0; }

}  // namespace

namespace mc::traffic_step {

void NoteItem(uint32_t item) {
    if (!Wanted() || !Plausible(item)) return;
    const uint8_t* base = larecomp::guest::Membase();
    if (!base) return;
    const uint32_t car = ReadGuestU32(base, item + kItemCar);
    if (!Plausible(car)) return;
    std::lock_guard<std::mutex> guard(g_lock);
    g_cars[car].item = item;
}

void OnHandOver(uint8_t* base) {
    using namespace larecomp::traffic_step;
    static Steps steps;
    static uint64_t update = 0;
    static bool running = false;
    if (!Wanted()) {
        if (running) {  // forget what was seen, once, so that turning it on again starts afresh
            std::lock_guard<std::mutex> guard(g_lock);
            g_cars.clear();
            steps = Steps{};
            running = false;
        }
        return;
    }
    running = true;
    steps.Take(ReadGuestF32(base, kGameClock + kClockStep), ReadGuestF32(base, kGameClock + kClockStepUnscaled));
    ++update;
    const bool fix = larecomp::settings::mcla_traffic_step_fix.Get();
    const float lift = static_cast<float>(larecomp::settings::mcla_traffic_trace_lift.Get());

    const uint32_t mgr = ReadGuestU32(base, kAmbientMgrPtr);
    const uint32_t pool = Plausible(mgr) ? ReadGuestU32(base, mgr + 12) : 0;  // class 0: the cars
    uint32_t node = Plausible(pool) ? ReadGuestU32(base, pool + 8) : 0;       // the live list
    const uint32_t buffer = ReadGuestU32(base, kRenderIndex) & 1;

    std::lock_guard<std::mutex> guard(g_lock);
    for (int walked = 0; Plausible(node) && walked < 400; ++walked, node = ReadGuestU32(base, node + 4)) {
        const uint32_t car = ReadGuestU32(base, node);
        if (!Plausible(car)) continue;
        float now[3];
        for (uint32_t i = 0; i < 3; ++i) now[i] = ReadGuestF32(base, car + kCarSimulation + kPosition + 4 * i);
        Car& seen = g_cars[car];
        const uint32_t item = seen.item;
        if (seen.update == update - 1 && Plausible(item) && ReadGuestU32(base, item + kItemCar) == car) {
            const uint32_t blocks = ReadGuestU32(base, item + kItemBlocks);
            const uint32_t block = Plausible(blocks) ? ReadGuestU32(base, blocks + 4 * (buffer + 2)) : 0;
            float root[3];
            if (Plausible(block))
                for (uint32_t i = 0; i < 3; ++i) root[i] = ReadGuestF32(base, block + kBlockRoot + 4 * i);
            if (Plausible(block) && FreshRoot(root, seen.at)) {
                float add[3] = {};
                if (!fix || (base[car + kCarFlags] & kPhysics) || !DrawOffset(now, seen.at, steps, add)) add[0] = add[1] = add[2] = 0.0f;
                add[0] += lift;  // debug: a shift large enough to see which parts of the car go with it
                add[1] += lift;
                if (add[0] != 0.0f || add[1] != 0.0f || add[2] != 0.0f)
                    for (uint32_t i = 0; i < 3; ++i) WriteGuestF32(base, block + kBlockRoot + 4 * i, root[i] + add[i]);
            }
        }
        for (int i = 0; i < 3; ++i) seen.at[i] = now[i];
        seen.update = update;
    }
    if (g_cars.size() > 2048) g_cars.clear();
}

}  // namespace mc::traffic_step

#else  // REXGLUE_HAS_XEO3_TARGET

namespace mc::traffic_step {
void NoteItem(uint32_t) {}
void OnHandOver(uint8_t*) {}
}  // namespace mc::traffic_step

#endif
