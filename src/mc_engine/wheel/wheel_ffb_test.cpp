// Force feedback's rules that need no device (wheel_ffb_core.h), with a made-up wheel. Exit 0 = passed.

#include "wheel_ffb_core.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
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
// one whose positive force turns it the other way, `one_way` one that moves the same way whatever the push (a hand).
// `hand` turns it by that much every tick, force or none; `shake` is noise on the reading.
struct Wheel {
    int friction = 0, way = 1;
    float speed = 0.0005f;  // per tick and per percent above the friction
    float hand = 0.0f;
    float shake = 0.0f;
    bool one_way = false;
    float pos = 0.0f;
};

struct Run {
    Calibration c;
    Result result = Result::kRunning;
    int force = 0, strongest = 0, pushes = 0, backward = 0;
    int64_t now = 0, pushed_ms = 0, ended = 0;
    float furthest = 0.0f;

    explicit Run(Wheel w, bool strong = false, int strength = 70, int64_t until_ms = 60000) {
        const float from = w.pos;
        c.Start(now, w.pos, strong, strength);
        for (int tick = 0; now < until_ms && result == Result::kRunning; ++tick) {
            now += 4;
            const int size = std::abs(force);
            if (size > w.friction) {
                const float way = w.one_way ? 1.0f : float(w.way * (force > 0 ? 1 : -1));
                w.pos += way * w.speed * float(size - w.friction);
            }
            w.pos += w.hand;
            if (force) pushed_ms += 4;
            furthest = std::fmax(furthest, std::fabs(w.pos - from));
            const Calibration::Out out = c.Tick(now, w.pos + (tick & 1 ? w.shake : -w.shake), true);
            if (out.set) {
                if (out.percent) ++pushes;
                if (out.percent < 0) ++backward;
                force = out.percent;
                if (std::abs(force) > strongest) strongest = std::abs(force);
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
    CHECK(r.strongest == 4 && r.pushes == 2 && r.backward == 1 && r.force == 0);
    // Each push ends the moment the wheel has clearly moved, not after its 0.3 s.
    CHECK(r.pushed_ms < 200 && r.furthest < 0.05f);
    CHECK(r.ended < 1700);
}

void OtherWheelsStopAt18() {
    Wheel w;
    w.friction = 100;
    const Run r(w);
    CHECK(r.result == Result::kUnknown && r.c.sign() == 0 && !r.c.disagreed());
    CHECK(r.pushes == kGentlePushCount && r.strongest == 18 && r.force == 0);
    CHECK(r.pushed_ms <= kGentlePushCount * (kPushMs + 4));
    CHECK(kNudgeLimitMs > kPushMs && kNudgeLimitMs <= 500);
}

void GearedWheel() {
    for (const int way : {1, -1}) {
        Wheel w;
        w.friction = 21;  // more than 18
        w.way = way;
        const Run r(w, true);
        CHECK(r.result == Result::kFound && r.c.sign() == way);
        CHECK(r.strongest == 25 && r.pushes == 5 && r.force == 0);
    }
    Wheel stuck;
    stuck.friction = 100;
    const Run r(stuck, true);
    CHECK(r.result == Result::kUnknown && r.pushes == kPushCount && r.strongest == 32);
}

void WhichWheels() {
    for (const int pid : {0xc294, 0xc299, 0xc29b, 0xc24f, 0xc262, 0xc266, 0xc26e}) CHECK(NeedsStrongNudge(0x046d, uint16_t(pid)));
    for (const int pid : {0xb677, 0xb67f}) CHECK(NeedsStrongNudge(0x044f, uint16_t(pid)));
    for (const int pid : {0xc268, 0xc272}) CHECK(!NeedsStrongNudge(0x046d, uint16_t(pid)));  // PRO: direct drive
    CHECK(!NeedsStrongNudge(0x044f, 0xb66e));  // T300
    CHECK(!NeedsStrongNudge(0x0eb7, 0x0020) && !NeedsStrongNudge(0x346e, 0x0004) && !NeedsStrongNudge(0, 0));
}

void Strength() {
    CHECK(NudgePercent(4, 100) == 32 && NudgePercent(4, 70) == 32 && NudgePercent(0, 100) == 4);
    CHECK(NudgePercent(4, 50) == 23 && NudgePercent(2, 35) == 9 && NudgePercent(2, 1) == 9 && NudgePercent(4, 0) == 0);
    Wheel w;
    w.friction = 100;
    const Run half(w, false, 35);
    CHECK(half.strongest == 9 && half.pushes == kGentlePushCount);
    const Run none(w, true, 0);
    CHECK(none.result == Result::kUnknown && none.pushes == 0);
}

// A hand, or anything that moves the wheel the same way for both pushes, gives no direction.
void PushesMustAgree() {
    Wheel w;
    w.one_way = true;
    w.speed = 0.002f;
    const Run r(w);
    CHECK(r.result == Result::kUnknown && r.c.sign() == 0 && r.c.disagreed());
    CHECK(r.pushes == 2 && r.force == 0);
}

void SlowButSeen() {
    Wheel w;
    w.friction = 3;
    w.speed = 0.0001f;  // by the end of the push: past what can be told, short of "clearly"
    const Run r(w);
    CHECK(r.result == Result::kFound && r.c.sign() == 1 && r.pushes == 2);
    CHECK(r.pushed_ms >= 2 * kPushMs);
}

// A wheel that shakes is still "still", and its shaking is not taken for the push.
void NoisyWheel() {
    Wheel w;
    w.shake = 0.007f;
    w.speed = 0.002f;
    const Run r(w);
    CHECK(r.result == Result::kFound && r.c.sign() == 1);
    w.friction = 100;
    const Run dead(w);
    CHECK(dead.result == Result::kUnknown && dead.pushes == kGentlePushCount);
}

void HeldBack() {
    Calibration c;
    c.Start(0, 0.0f, false, 70);
    int64_t now = 0;
    for (; now < 60000; now += 4) {
        const Calibration::Out out = c.Tick(now, 0.0f, false);
        // Not "keep waiting": the caller plays centring and damping meanwhile, as for a wheel replugged on the road.
        CHECK(!out.set && out.result == Result::kLater);
    }
    const int64_t open_from = now;
    Calibration::Out out;
    while (!(out = c.Tick(now, 0.0f, true)).set && now < open_from + 5000) now += 4;
    CHECK(out.percent == 4 && now - open_from >= kFirstStillMs - 8);
    // Closed in the middle of a push: it ends on that tick, and the same one is made again later.
    out = c.Tick(now += 4, 0.0f, false);
    CHECK(out.set && out.percent == 0 && out.result == Result::kLater);
    while (!(out = c.Tick(now += 4, 0.0f, true)).set && now < open_from + 10000) {}
    CHECK(out.percent == 4);
    // A stall in the middle of a push: what the wheel did meanwhile says nothing.
    out = c.Tick(now += 500, 0.3f, true);
    CHECK(out.set && out.percent == 0 && c.sign() == 0 && out.result == Result::kRunning);
    while (!(out = c.Tick(now += 4, 0.3f, true)).set && now < open_from + 20000) {}
    CHECK(out.percent == 4);  // still the first push, not the one back
}

// Someone turning the wheel is not mistaken for the force, and it is not pushed meanwhile.
void BeingTurned() {
    Wheel w;
    w.hand = -0.001f;
    const Run r(w);
    CHECK(r.result == Result::kUnknown && r.pushes == 0 && r.strongest == 0);
    CHECK(r.ended >= kGiveUpMs && r.ended < kGiveUpMs + 100);
}

void Output() {
    CHECK(ConstantOut(1.0f, 100, 1, 32767) == 32767);
    CHECK(ConstantOut(1.0f, 100, -1, 32767) == -32767);
    CHECK(ConstantOut(1.0f, 100, 0, 32767) == 0);
    CHECK(ConstantOut(-0.5f, 50, 1, 32767) == -8192);
}

void Words() {
    CHECK(std::strstr(ReportText(Report::kWorking, true, 0), "strength is 0") != nullptr);
    CHECK(std::strstr(ReportText(Report::kBusy, true, 0), "strength") == nullptr);
    CHECK(ReportText(Report::kCentringOnly, true, 70, 0) == ReportText(Report::kNoDirection, true, 70, 0));
    CHECK(std::strstr(ReportText(Report::kStopped, true), "Close this window") != nullptr);
    CHECK(ReportArmed(true, 1) == Report::kWorking && ReportArmed(false, -1) == Report::kWorking);
    CHECK(ReportArmed(true, 0) == Report::kCentringOnly && ReportArmed(false, 0) == Report::kNoDirection);
    for (int i = 0; i <= int(Report::kPanic); ++i) {
        CHECK(std::strlen(ReportText(Report(i), true)) > 0);
        CHECK(std::strstr(ReportText(Report(i), false), "turned off") != nullptr);
        for (int j = 0; j < i; ++j) CHECK(std::strcmp(ReportText(Report(i), true), ReportText(Report(j), true)) != 0);
    }
}

}  // namespace

int main() {
    StrongBase();
    OtherWheelsStopAt18();
    GearedWheel();
    WhichWheels();
    Strength();
    PushesMustAgree();
    SlowButSeen();
    NoisyWheel();
    HeldBack();
    BeingTurned();
    Output();
    Words();
    std::printf(g_failed ? "%d check(s) failed\n" : "wheel_ffb_test: passed\n", g_failed);
    return g_failed ? 1 : 0;
}
