#include "axle.h"
#include <limits>
int main() {
    using namespace mc::axle;
    auto same = [](double a, double b) { return std::abs(a-b)<1e-10; };
    for (int parts : {1,2,4,5,8}) {
        double b=1;
        Clock c;
        for (int i=0;i<parts;i++) {
            b=c.Step(b,.02,-40,10,.95,period/parts);
        }
        if (!same(b,1.002)) return 2;
    }
    Clock c;
    for (int i=0;i<3;i++) c.Step(1,.02,40,10,.95,period*.4);
    if (!same(c.time,period*.2)) return 3;
    c.Reset();
    if (c.time || c.torque || c.speed || c.response || c.limit) return 4;
    c.Step(1,.02,40,10,.95,period*.5);
    if (!same(c.Step(1,0,20,10,.95,period*.5),1+.1*.8/60)) return 5;
    for (double bad : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        c.Step(1,.02,40,10,.95,period*.5);
        if (c.Step(1,bad,40,10,.95,period*.1)!=1 || c.time) return 6;
    }

    Table table;
    auto step = [&](unsigned drive, unsigned car, float dt, double& result) {
        return table.Apply(drive, car, 1, std::bit_cast<uint32_t>(dt), result, 1, .02, 40, 10, .95);
    };
    double value = 0;
    const double original = .1f * std::fma(1.f, 9.f, 1.02f);
    for (int fps = 28; fps <= 75; ++fps) {
        value = original;
        const bool changed = step(1, 1, .5f / fps, value);
        if (changed != (fps > 30)) return 7;
        if (!changed && std::bit_cast<uint64_t>(value) != std::bit_cast<uint64_t>(original)) return 8;
    }
    // Sweep through the reference in both directions, with two solver calls per frame.
    table = {};
    double elapsed = 0;
    double ratio = 1;
    for (int frame = 0; frame < 95; ++frame) {
        const int fps = 75 - std::abs(47 - frame);
        const float dt = .5f / fps;
        for (int half = 0; half < 2; ++half) {
            value = original;
            const bool active = table.Apply(1, 1, frame, std::bit_cast<uint32_t>(dt), value,
                                            ratio, .02, 40, 10, .95);
            if (fps <= 30) {
                if (active || value != original) return 15;
                elapsed = 0;
                ratio = 1;
                continue;
            }
            elapsed += dt;
            if (elapsed >= period - 1e-9) {
                elapsed -= period;
                ratio = static_cast<float>(std::lerp(ratio, std::min(ratio + .02, 1 / .95), .1));
            }
            if (std::abs(value - ratio) > 1e-6) return 16;
        }
    }
    table = {};
    step(1, 2, 1.f/120, value);
    step(1601, 3, 1.f/120, value);
    table.Forget(1);
    step(1, 2, 1.f/120, value);
    if (value != 1) return 9;
    step(1601, 3, 1.f/120, value);
    if (value != static_cast<float>(1.002)) return 10;
    step(1, 4, 1.f/120, value);
    if (value != 1) return 11;
    table = {};
    for (unsigned i = 1; i <= 100; ++i)
        if (!step(i * 1600, i, 1.f/120, value)) return 12;
    if (step(101, 101, 1.f/120, value)) return 13;
    table.Forget(50 * 1600);
    if (!step(101, 101, 1.f/120, value)) return 14;

    // A race and its replay, paused for 300 drawn frames late in an interval. A clock counted in updates goes on where it
    // was; one counted in frames would start again. 40 steps at 144 a second hold 16 whole intervals, and only 15 when the
    // clock starts again after the 14th.
    auto run = [&](int pause_at, bool count_frames) {
        Table cars;
        uint64_t updates = 0, frames = 0;
        double car = 1;
        for (int i = 0; i < 40; ++i) {
            if (i == pause_at) frames += 300;
            ++updates;
            ++frames;
            cars.Apply(1, 2, count_frames ? frames : updates, std::bit_cast<uint32_t>(1.f / 144), car, car, .02, 40, 10, .95);
        }
        return car;
    };
    const double race = run(-1, false);
    if (run(14, false) != race) return 21;
    if (run(14, true) == race) return 22;

    // Destroy a drive halfway through an interval. Its storage now belongs
    // to an unrelated object while a colliding drive finishes its step.
    table = {};
    double storage = 0;
    if (!step(1, 2, 1.f/120, storage)) return 17;
    step(1601, 3, 1.f/120, value);
    table.Forget(1);
    storage = -57;
    if (table.Find(1, false)) return 18;
    step(1601, 3, 1.f/120, value);
    if (storage != -57 || value != static_cast<float>(1.002)) return 19;
    if (!step(1, 4, 1.f/120, value) || value != 1 || storage != -57) return 20;
}
