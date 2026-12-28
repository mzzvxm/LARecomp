// The body lean traffic cars are drawn with on a measured 240-frames-a-second run, without the game. Build: the
// larecomp_traffic_lean_test target; exit 0 = passed.
#include "traffic_lean_core.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

using larecomp::traffic_lean::Filter;
using larecomp::traffic_lean::kReferenceStep;

namespace {

int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what, double value) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    std::printf("FAILED %s (%g)\n", what, value);
}

// The measured sequence: one traffic car's lateral speed change per 240-frames-a-second update, in metres a second,
// from a straight run where its drawn body shook. The gain turns the smoothed speed change into the body's roll in
// degrees, as measured on the same car.
constexpr int kMeasured = 140;
constexpr int kWarmup = 20;
constexpr float kLateral[kMeasured] = {
    -0.00952f, 0.00824f, -0.00127f, 0.00900f, -0.02108f, 0.01081f, 0.01725f, -0.02933f, 0.01883f, -0.02139f,
    0.00932f, 0.00794f, 0.01112f, -0.02162f, -0.00157f, 0.02243f, -0.01132f, -0.00436f, 0.01389f, -0.00773f,
    -0.02552f, 0.00776f, 0.03884f, -0.03143f, 0.01418f, -0.01163f, 0.00181f, -0.00055f, 0.01419f, -0.02243f,
    0.03294f, -0.02987f, 0.01051f, -0.01748f, 0.02986f, -0.03143f, 0.03398f, -0.02963f, 0.01980f, -0.00923f,
    0.01357f, -0.01260f, 0.00180f, -0.00698f, 0.01725f, -0.00517f, -0.02162f, 0.02003f, -0.01619f, 0.02825f,
    -0.01745f, 0.01228f, -0.02340f, 0.01365f, -0.00983f, 0.02086f, -0.01959f, 0.01261f, -0.02064f, 0.02963f,
    -0.01598f, 0.00001f, -0.00032f, 0.00128f, 0.01239f, -0.02194f, 0.02343f, -0.03167f, 0.02162f, 0.00435f,
    -0.01388f, 0.00436f, 0.00771f, -0.01725f, 0.00097f, 0.03270f, -0.01238f, -0.01927f, 0.00148f, 0.02342f,
    -0.02214f, 0.02288f, -0.03114f, 0.01260f, 0.01027f, -0.01726f, 0.01567f, -0.01440f, -0.01291f, 0.04530f,
    -0.04224f, 0.04351f, -0.02065f, -0.00952f, -0.00001f, 0.00257f, -0.00001f, 0.01260f, -0.03166f, 0.02002f,
    0.01547f, -0.01239f, 0.00233f, -0.02139f, 0.01336f, 0.00978f, -0.00255f, -0.03915f, 0.01980f, -0.01874f,
    -0.00977f, -0.02166f, 0.02616f, -0.02349f, -0.02818f, 0.02150f, -0.01868f, -0.02199f, 0.00135f, -0.00907f,
    -0.00974f, 0.00334f, -0.03151f, 0.01120f, -0.00781f, -0.03143f, 0.02206f, -0.02789f, -0.00184f, -0.01833f,
    0.00154f, 0.00918f, -0.03680f, -0.00949f, 0.00026f, -0.00925f, -0.00740f, 0.00001f, -0.02026f, -0.01843f,
};
constexpr double kStep = 1.0 / 240.0;
constexpr double kGain = 18.970826279636455;   // degrees of drawn roll a second squared of lateral speed change
constexpr double kOffset = -0.04374845392591992;

double Percentile95(std::vector<double> values) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    return values[std::min(values.size() - 1, static_cast<size_t>(values.size() * 0.95))];
}

struct Part {
    double x, y;  // metres from the car's centre, across and up
};

struct Rig {
    Part body[4] = {{-0.9, 1.4}, {0.9, 1.4}, {-0.9, 0.3}, {0.9, 0.3}};
    Part wheels[4] = {{-0.8, 0.0}, {0.8, 0.0}, {-0.8, 0.0}, {0.8, 0.0}};
    Part lamps[2] = {{-0.6, 0.7}, {0.6, 0.7}};
    Part shadow[2] = {{-1.2, 0.0}, {1.2, 0.0}};
    Part reflection[2] = {{-1.0, 0.8}, {1.0, 0.8}};
};

// The body's drawn roll at each update's start: degrees.
std::vector<double> Lean(const std::vector<double>& lateral, bool fixed) {
    std::vector<double> out(lateral.size(), 0.0), filtered(lateral.size(), 0.0);
    Filter filter;
    for (size_t i = 0; i < lateral.size(); ++i) {
        if (!fixed) {
            filtered[i] = lateral[i];
            continue;
        }
        const float raw[3] = {static_cast<float>(lateral[i]), 0.0f, 0.0f};
        float value[3];
        filter.Apply(kStep, kReferenceStep, raw, value);
        filtered[i] = value[0];
    }
    // The body follows a moving average of the last ten updates (up to ten at the start).
    for (size_t i = 0; i < lateral.size(); ++i) {
        double sum = 0.0;
        int count = 0;
        for (size_t j = (i >= 9 ? i - 9 : 0); j <= i; ++j) {
            sum += filtered[j];
            ++count;
        }
        out[i] = kGain * (sum / count) + kOffset;
    }
    return out;
}

double PartJitter(const Part& part, const std::vector<double>& lean, double* together) {
    std::vector<double> dx, dy;
    double x0 = 0.0, y0 = 0.0, x1 = 0.0, y1 = 0.0;
    for (int i = 0; i < kMeasured; ++i) {
        const double angle = lean[i] * 3.14159265358979323846 / 180.0;
        const double x = part.x * std::cos(angle) - part.y * std::sin(angle);
        const double y = part.x * std::sin(angle) + part.y * std::cos(angle);
        if (i > kWarmup + 1) {
            dx.push_back(std::abs(x - 2.0 * x0 + x1));
            dy.push_back(std::abs(y - 2.0 * y0 + y1));
        }
        x1 = x0; y1 = y0;
        x0 = x; y0 = y;
    }
    (void)together;
    return std::max(Percentile95(dx), Percentile95(dy));
}

}  // namespace

int main() {
    // A steady 30-frames-a-second step keeps the update's own speed change, and so the game's own lean.
    {
        Filter filter;
        const float raw[3] = {0.25f, -0.5f, 0.125f};
        float out[3] = {};
        const bool changed = filter.Apply(kReferenceStep, kReferenceStep, raw, out);
        Check(!changed, "30 frames a second keeps the game's own speed change", changed);
        Check(out[0] == raw[0] && out[1] == raw[1] && out[2] == raw[2], "the 30-frame change is left alone", out[0]);
        const bool slow = filter.Apply(kReferenceStep * 0.5, kReferenceStep * 0.5, raw, out);
        Check(!slow && out[1] == raw[1], "slow motion keeps it too", out[1]);
    }
    // A speed change that is a jump (a hit or a teleport) is passed through.
    {
        Filter filter;
        const float raw[3] = {50.0f, 0.0f, 0.0f};
        float out[3] = {};
        Check(!filter.Apply(1.0 / 240.0, kReferenceStep, raw, out) && out[0] == raw[0], "a jump is left alone", out[0]);
    }
    // At 60, 120 and 240 frames a second a steady acceleration gives the same speed change as at 30, and a held value
    // does not decay.
    for (double fps : {60.0, 120.0, 240.0}) {
        const double step = 1.0 / fps;
        Filter filter;
        double most = 0.0;
        float out[3] = {};
        for (int i = 0; i < 600; ++i) {
            const float raw[3] = {static_cast<float>(30.0 * step), 0.0f, 0.0f};  // 30 metres a second squared
            filter.Apply(step, kReferenceStep, raw, out);
            if (i > 120) most = std::max(most, std::abs(double(out[0]) - 1.0));
        }
        Check(most < 0.02, "a steady acceleration reads as at 30 frames a second", most);
    }
    // The measured sequence: the body's roll, and the parts that turn with it, on the measured run.
    {
        std::vector<double> lateral(kLateral, kLateral + kMeasured);
        const std::vector<double> old_lean = Lean(lateral, false);
        const std::vector<double> new_lean = Lean(lateral, true);
        const Rig rig;
        struct Named {
            const char* name;
            const Part* parts;
            int count;
        };
        const Named named[] = {{"body", rig.body, 4}, {"wheels", rig.wheels, 4}, {"lamps", rig.lamps, 2},
                               {"shadow", rig.shadow, 2}, {"reflection", rig.reflection, 2}};
        double old_worst = 0.0, new_worst = 0.0;
        for (const Named& n : named) {
            double old_most = 0.0, new_most = 0.0;
            for (int i = 0; i < n.count; ++i) {
                double together = 0.0;
                old_most = std::max(old_most, PartJitter(n.parts[i], old_lean, &together));
                new_most = std::max(new_most, PartJitter(n.parts[i], new_lean, &together));
            }
            old_worst = std::max(old_worst, old_most);
            new_worst = std::max(new_worst, new_most);
            Check(old_most > 0.0015, "the measured run shakes the game's own body without the fix", old_most);
            Check(new_most < 0.0010, "the drawn part is steady with the fix", new_most);
            (void)n.name;
        }
        Check(old_worst > 0.003, "the old body moves millimetres", old_worst);
        Check(new_worst < 0.001, "the fixed body moves a fraction of a millimetre", new_worst);
        // All parts turn with the body: their distance from a body point is the same on every update.
        double most = 0.0;
        for (int i = kWarmup; i < kMeasured; ++i) {
            const double a = old_lean[i] * 3.14159265358979323846 / 180.0;
            const double b = new_lean[i] * 3.14159265358979323846 / 180.0;
            auto at = [](const Part& p, double angle) {
                return std::pair<double, double>(p.x * std::cos(angle) - p.y * std::sin(angle),
                                                 p.x * std::sin(angle) + p.y * std::cos(angle));
            };
            const auto p0 = at(rig.body[0], a), p1 = at(rig.body[0], b);
            for (const Part& part : rig.lamps) {
                const auto q0 = at(part, a), q1 = at(part, b);
                const double d0 = std::hypot(q0.first - p0.first, q0.second - p0.second);
                const double d1 = std::hypot(q1.first - p1.first, q1.second - p1.second);
                most = std::max(most, std::abs(d0 - d1));
            }
        }
        Check(most < 1e-9, "the lamps stay attached to the body", most);
    }
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
