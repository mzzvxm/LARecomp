#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <bit>
#include <cstdint>

namespace mc::axle {
constexpr double period = 1.0 / 60.0;

struct Clock {
    double time{}, torque{}, speed{}, response{}, limit{};
    void Reset() { *this = {}; }

    double Step(double old, double delta, double omega, double slope, double lower, double dt) {
        if (!(std::isfinite(old) && old > 0 && std::isfinite(delta) && std::isfinite(omega) &&
              std::isfinite(slope) && slope > 0 && lower > 0 && lower <= 1 &&
              dt > 0 && dt <= 0.25 && std::isfinite(delta * omega * slope))) {
            Reset();
            return 1;
        }
        while (dt > 0) {
            const double part = std::min(dt, period - time);
            torque += (delta * omega * slope) * part;
            speed += omega * part;
            response += slope * part;
            limit += lower * part;
            time += part;
            dt -= part;
            if (time < period - 1e-9) break;
            const double bound = limit / time;
            const double change = std::abs(speed) > 1e-10 ? torque * time / (speed * response) : 0;
            if (std::abs(speed) > 1e-10 && std::isfinite(change) && bound > 0 && bound <= 1)
                old = std::lerp(old, std::clamp(old + change, bound, 1 / bound), 0.1);
            Reset();
        }
        return old;
    }
};

// The game's updates that step the cars, which is what Table::Apply counts in. Frames are not updates: a paused game keeps
// drawing and steps nothing. Counting frames started every clock again after a pause, which a replay does not repeat at
// the same place as its race, so a pause in either one ended the replay.
inline std::atomic<uint64_t> g_updates{0};

struct Entry {
    uint32_t drive{}, car{};
    uint64_t tick{};
    float last{};
    Clock clock;
};

// One free pair per car. Probe past holes left by destroyed cars.
struct Table {
    Entry slots[100]{};

    Entry* Find(uint32_t drive, bool create) {
        if (!drive) return nullptr;
        Entry* empty = nullptr;
        for (unsigned i = 0; i < 100; ++i) {
            auto& slot = slots[((drive >> 4) + i) % 100];
            if (slot.drive == drive) return &slot;
            if (!slot.drive && !empty) empty = &slot;
        }
        return create ? empty : nullptr;
    }

    void Forget(uint32_t drive) {
        if (auto* slot = Find(drive, false)) *slot = {};
    }

    bool Apply(uint32_t drive, uint32_t car, uint64_t tick, uint32_t bits, double& result,
               double old, double delta, double omega, double slope, double lower) {
        // Accept either rounding of the reference step without touching the original result.
        if (!bits || bits >= std::bit_cast<uint32_t>(1.f / 60.f) - 1) {
            Forget(drive);
            return false;
        }
        auto* slot = Find(drive, true);
        if (!slot) return false;
        if (slot->car != car || tick - slot->tick > 1 || slot->last != old)
            slot->clock.Reset();
        slot->drive = drive;
        slot->car = car;
        slot->tick = tick;
        slot->last = static_cast<float>(slot->clock.Step(old, delta, omega, slope, lower, std::bit_cast<float>(bits)));
        result = slot->last;
        return true;
    }
};
}  // namespace mc::axle
