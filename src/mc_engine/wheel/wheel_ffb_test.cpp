// Force feedback's rules that need no device (wheel_ffb_core.h), with a made-up wheel. Exit 0 = passed.

#include "wheel_ffb_core.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>

using namespace larecomp::wheel::ffb;
using Result = Calibration::Result;

namespace {

int g_failed = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_failed;                                                \
        }                                                              \
    } while (0)

// A wheel that stays put until the force is above its friction, then turns with what is left over. `way` is -1 for
// one whose positive force turns it the other way. `hand` turns it by that much every tick, force or none.
struct Wheel {
    int friction = 0, way = 1;
    float speed = 0.0005f;  // per tick and per percent above the friction
    float hand = 0.0f;
    float pos = 0.0f;
};

struct Run {
    Calibration c;
    Result result = Result::kRunning;
    int force = 0, strongest = 0, pushes = 0;
    int64_t now = 0, pushed_ms = 0, ended = 0;
    float furthest = 0.0f;

    explicit Run(Wheel w, int64_t until_ms = 30000) {
        const float from = w.pos;
        c.Start(now, w.pos);
        while (now < until_ms && result == Result::kRunning) {
            now += 4;
            if (force > w.friction) w.pos += w.way * w.speed * float(force - w.friction);
            w.pos += w.hand;
            if (force) pushed_ms += 4;
            furthest = std::fmax(furthest, std::fabs(w.pos - from));
            const Calibration::Out out = c.Tick(now, w.pos);
            if (out.set) {
                if (out.percent) ++pushes;
                force = out.percent;
                if (force > strongest) strongest = force;
            }
            result = out.result;
        }
        ended = now;
    }
};

void StrongBase() {
    Wheel w;
    w.speed = 0.002f;
    const Run r(w);
    CHECK(r.result == Result::kFound && r.c.sign() == 1);
    CHECK(r.strongest == 4 && r.pushes == 1 && r.force == 0);
    // The push ends the moment the wheel has clearly moved, not after its 0.3 s.
    CHECK(r.pushed_ms < 100 && r.furthest < 0.04f);
    CHECK(r.ended < 1000);
}

void GearedWheel() {
    for (const int way : {1, -1}) {
        Wheel w;
        w.friction = 21;  // more than the old ladder's 18
        w.way = way;
        const Run r(w);
        CHECK(r.result == Result::kFound && r.c.sign() == way);
        CHECK(r.strongest == 25 && r.pushes == 4 && r.force == 0);
    }
}

void WillNotMove() {
    Wheel w;
    w.friction = 100;
    const Run r(w);
    CHECK(r.result == Result::kUnknown && r.c.sign() == 0);
    CHECK(r.pushes == kPushCount && r.strongest == 32 && r.force == 0);
    CHECK(r.pushed_ms <= kPushCount * (kPushMs + 4));
}

void SlowButSeen() {
    Wheel w;
    w.friction = 3;
    w.speed = 0.0001f;  // by the end of the push: past what can be told, short of "clearly"
    const Run r(w);
    CHECK(r.result == Result::kFound && r.c.sign() == 1 && r.pushes == 1);
    CHECK(r.pushed_ms >= kPushMs);
}

// Someone turning the wheel is not mistaken for the force, and it is not pushed meanwhile.
void BeingTurned() {
    Wheel w;
    w.hand = -0.001f;
    const Run r(w);
    CHECK(r.result == Result::kUnknown && r.pushes == 0 && r.strongest == 0);
    CHECK(r.ended >= kGiveUpMs && r.ended < kGiveUpMs + 100);

    Calibration c;
    c.Start(0, 0.0f);
    float pos = 0.0f;
    int64_t now = 0;
    for (; now < 3000; now += 4) CHECK(!c.Tick(now, pos -= 0.001f).set);
    const int64_t still_from = now;
    while (!c.Tick(now, pos).set && now < 6000) now += 4;
    CHECK(now - still_from >= kFirstStillMs - 8 && now - still_from < kFirstStillMs + 50);
}

void Output() {
    CHECK(ConstantOut(1.0f, 100, 1, 32767) == 32767);
    CHECK(ConstantOut(1.0f, 100, -1, 32767) == -32767);
    CHECK(ConstantOut(1.0f, 100, 0, 32767) == 0);
    CHECK(ConstantOut(-0.5f, 50, 1, 32767) == -8192);
}

void Words() {
    CHECK(ReportArmed(true, 1) == Report::kWorking && ReportArmed(false, -1) == Report::kWorking);
    CHECK(ReportArmed(true, 0) == Report::kCentringOnly && ReportArmed(false, 0) == Report::kNoDirection);
    for (int i = 0; i <= int(Report::kNotHere); ++i) {
        CHECK(std::strlen(ReportText(Report(i), true)) > 0);
        CHECK(std::strstr(ReportText(Report(i), false), "turned off") != nullptr);
        for (int j = 0; j < i; ++j) CHECK(std::strcmp(ReportText(Report(i), true), ReportText(Report(j), true)) != 0);
    }
}

}  // namespace

int main() {
    StrongBase();
    GearedWheel();
    WillNotMove();
    SlowButSeen();
    BeingTurned();
    Output();
    Words();
    std::printf(g_failed ? "%d check(s) failed\n" : "wheel_ffb_test: passed\n", g_failed);
    return g_failed ? 1 : 0;
}
