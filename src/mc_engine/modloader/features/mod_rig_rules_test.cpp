// Check of the mod rig's rules (mod_rig_rules.h). A program of its own: no ReXGlue, no guest, no game; exit 0
// when every check holds.
//
//   clang++ -std=c++23 -O1 -Wall -Wextra -I src/mc_engine/modloader/features src/mc_engine/modloader/features/mod_rig_rules_test.cpp -o mod_rig_rules_test

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>

#include "mod_rig_rules.h"

using namespace mc::modrig;

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAIL: %s\n", what);
    }
}

bool Near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

float Eval(const char* text, const Inputs& in) {
    Expression e;
    std::string error;
    if (!e.Parse(text, error)) {
        std::printf("parse: %s\n", error.c_str());
        return std::numeric_limits<float>::quiet_NaN();
    }
    return e.Evaluate(in);
}

bool Refused(const std::string& text) {
    Expression e;
    std::string error;
    return !e.Parse(text, error) && !error.empty() && e.Evaluate({}) == 0.0f;
}

}  // namespace

int main() {
    Inputs in;
    in.throttle = 1;
    in.brake = 0.25f;
    in.handbrake = 0.5f;
    in.steer = -0.8f;
    in.speed = 30;

    Check(Near(Eval("max(brake, handbrake)", in), 0.5f), "max");
    Check(Near(Eval("5.5 + 24 * throttle", in), 29.5f), "precedence");
    Check(Near(Eval("-(1 + 2) * 2 - -1", in), -5.0f), "unary and parentheses");
    Check(Near(Eval("steer_left * step(60, speed_mph)", in), 0.8f), "steering past 60 mph");
    Check(Near(Eval("steer_right", in), 0.0f), "the other side");
    Check(Near(Eval("clamp(speed, 0, 10) / 4", in), 2.5f), "clamp");
    Check(Near(Eval("1 / (brake - 0.25)", in), 0.0f), "division by zero reads 0");

    const char* nozzle = "mix(mix(1, 0.5, step(0.0601, throttle)), 0.22, nos)";
    Check(Near(Eval(nozzle, {}), 1.0f), "nozzle idle");
    Check(Near(Eval(nozzle, in), 0.5f), "nozzle driving");
    in.nos = 1;
    Check(Near(Eval(nozzle, in), 0.22f), "nozzle nitrous");

    for (const char* bad : {"", "1 +", "boost", "max(1)", "max(1, 2", "(1", "1 2", "nope(1)", "1e999"})
        Check(Refused(bad), bad);
    Check(Refused(std::string(100, '(') + "1" + std::string(100, ')')), "deep nesting");
    std::string deep = "1";
    for (int i = 0; i < 40; ++i) deep = "mix(1, 1, " + deep + ")";
    Check(Refused(deep), "deep calls");
    std::string wide = "mix(1,2,3)";
    for (int i = 0; i < 20; ++i) wide = "mix(" + wide + ", 1, 0)";
    Check(Near(Eval(wide.c_str(), {}), 4.0f), "nested calls within the stack");
    std::string tall = "1";
    for (int i = 0; i < 12; ++i) tall = "1 + 1 * mix(1, 1, " + tall + ")";
    Check(Refused(tall), "more values at once than the stack holds");

    const Smoothing linear{3.2f, 2.5f, 0};
    Check(Near(Approach(0, 1, linear, 0.1f), 0.32f), "rise");
    Check(Near(Approach(1, 0, linear, 0.1f), 0.75f), "fall");
    Check(Near(Approach(0.5f, 1, linear, 0), 0.5f), "a pause holds");
    Check(Near(Approach(0, 1, linear, 5), 0.32f), "a long step is capped");
    Check(Near(Approach(0, 1, {}, 0.016f), 1.0f), "no smoothing");
    Check(Near(Approach(0, 1, {0, 0, 8}, 0.1f), 1 - std::exp(-0.8f)), "exponential");

    // A car turned a quarter about y, at (10, 20, 30); the w lanes hold marks.
    const Matrix root = {0, 0, -1, 7, 0, 1, 0, 7, 1, 0, 0, 7, 10, 20, 30, 7};
    Matrix bone = AtRest(root, {1, 2, 3});
    Check(Near(bone[12], 13) && Near(bone[13], 22) && Near(bone[14], 29), "rest in the car's space");
    const Matrix before = bone;
    ApplyLocal(bone, Rotation(Axis::kX, 0), {});
    bool same = true;
    for (int i = 0; i < 16; ++i) same = same && Near(bone[i], before[i]);
    Check(same, "no turn, no change");
    ApplyLocal(bone, Rotation(Axis::kX, 1.5707963f), {});
    Check(Near(bone[0], before[0]) && Near(bone[2], before[2]), "the hinge axis stays");
    Check(Near(bone[4], before[8]) && Near(bone[5], before[9]) && Near(bone[6], before[10]), "y goes to z");
    Check(Near(bone[12], before[12]) && Near(bone[14], before[14]), "turning about the origin does not move");
    Check(bone[3] == 7 && bone[7] == 7 && bone[11] == 7 && bone[15] == 7, "w lanes kept");

    // The pivot is the fixed point.
    const Vec3 pivot{-0.5f, 0.1f, 0.2f};
    const auto where = [&](const Matrix& m, int k) {
        return pivot[0] * m[k] + pivot[1] * m[4 + k] + pivot[2] * m[8 + k] + m[12 + k];
    };
    for (const Basis& local : {Rotation(Axis::kY, 0.3f), Rotation(Axis::kZ, -1.1f), Scaling(0.22f)}) {
        Matrix m = before;
        ApplyLocal(m, local, pivot);
        Check(Near(where(m, 0), where(before, 0)) && Near(where(m, 1), where(before, 1)) &&
                  Near(where(m, 2), where(before, 2)),
              "pivot fixed");
    }

    // Any axis agrees with the three named ones.
    for (const auto& [named, along] : {std::pair{Axis::kX, Vec3{1, 0, 0}}, std::pair{Axis::kY, Vec3{0, 1, 0}},
                                       std::pair{Axis::kZ, Vec3{0, 0, 1}}}) {
        const Basis a = Rotation(named, 0.7f), b = Rotation(along, 0.7f);
        bool equal = true;
        for (int r = 0; r < 3; ++r)
            for (int k = 0; k < 3; ++k) equal = equal && Near(a[r][k], b[r][k]);
        Check(equal, "axis vector matches the letter");
    }

    const Curve curve{{{0.22f, 4}, {0.5f, 2}, {1, 0}}};
    Check(Near(curve.Map(1), 0) && Near(curve.Map(0.75f), 1) && Near(curve.Map(0.5f), 2) &&
              Near(curve.Map(0.36f), 3),
          "curve between points");
    Check(Near(curve.Map(0), 4) && Near(curve.Map(2), 0), "curve flat past its ends");
    Check(Near(Curve{}.Map(0.3f), 0.3f), "no curve");

    // A petal: turned about its own hinge, then the whole nozzle yawed about its pivot. As rig rules that
    // is the yaw first and the hinge second, both pivots measured from the rest point.
    {
        const Vec3 origin{0.286961508f, 0.535772889f, 1.645967254f}, hinge{-0.389695871f, 0.644762440f, 1.645966351f};
        const Vec3 along{0.765314772f, 0.643656197f, 0}, centre{-0.29008f, 0.526318f, 1.65f};
        const float turn = 0.356484f, yaw = 0.17453292f;
        Matrix m = AtRest({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0}, origin);
        Vec3 p1{}, p2{};
        for (int k = 0; k < 3; ++k) p1[k] = centre[k] - origin[k], p2[k] = hinge[k] - origin[k];
        ApplyLocal(m, Rotation(Axis::kY, yaw), p1);
        ApplyLocal(m, Rotation(along, turn), p2);
        const Vec3 vertex{-0.7f, 0.15f, 0.3f};  // stored from the origin
        Vec3 got{};
        for (int k = 0; k < 3; ++k) got[k] = vertex[0] * m[k] + vertex[1] * m[4 + k] + vertex[2] * m[8 + k] + m[12 + k];
        // The same, written out on points of the car's space.
        Vec3 d{};
        for (int k = 0; k < 3; ++k) d[k] = origin[k] + vertex[k] - hinge[k];
        const float c = std::cos(turn), s = std::sin(turn), dot = along[0] * d[0] + along[1] * d[1] + along[2] * d[2];
        const Vec3 cross{along[1] * d[2] - along[2] * d[1], along[2] * d[0] - along[0] * d[2], along[0] * d[1] - along[1] * d[0]};
        Vec3 q{};
        for (int k = 0; k < 3; ++k) q[k] = hinge[k] + d[k] * c + cross[k] * s + along[k] * dot * (1 - c) - centre[k];
        const Vec3 want{centre[0] + std::cos(yaw) * q[0] + std::sin(yaw) * q[2], centre[1] + q[1],
                        centre[2] - std::sin(yaw) * q[0] + std::cos(yaw) * q[2]};
        Check(Near(got[0], want[0]) && Near(got[1], want[1]) && Near(got[2], want[2]), "hinge inside yaw");
    }

    // Names a file declares, and the inputs only effects ask for.
    {
        const std::vector<std::string> names{"power", "boost"};
        Expression e;
        std::string error;
        const float values[2] = {0.5f, 3};
        Inputs now;
        now.since_nos = 0.5f;
        now.random = 0.25f;
        Check(e.Parse("power * boost + random", error, &names) && Near(e.Evaluate(now, values), 1.75f), "named values");
        Check(Near(e.Evaluate(now), 0.25f), "without values they read 0");
        Check(e.Parse("1 - step(1.5, since_nos)", error, &names) && Near(e.Evaluate(now, values), 1), "just after nitrous");
        Check(Near(e.Evaluate({}, values), 0), "long before any nitrous");
        Check(Refused("power"), "a name no file declared");
    }

    std::printf("%s %d checks, %d failed\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
