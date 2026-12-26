// Force feedback's rules that need no device (wheel_ffb_core.h), with a made-up wheel. Exit 0 = passed.

#include "wheel_ffb_core.h"
#include "wheel_ffb_mix.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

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
    int turns_after = 0;  // above 0: from that push on it turns the other way, as a hand moving to and fro might
    float pos = 0.0f;
    bool spring = true;  // false: it accepts a spring and does nothing with it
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
                float way = w.one_way ? 1.0f : float(w.way * (force > 0 ? 1 : -1));
                if (w.turns_after > 0 && pushes > w.turns_after) way = -way;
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
    CHECK(r.strongest == 4 && r.pushes == 3 && r.backward == 1 && r.force == 0);
    // Each push ends the moment the wheel has clearly moved, not after its 0.3 s.
    CHECK(r.pushed_ms < 300 && r.furthest < 0.05f);
    CHECK(r.ended < 2500);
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
        CHECK(r.strongest == 25 && r.pushes == 6 && r.force == 0);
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

// Two pushes that agree are not enough: the third must too.
void ThirdPushMustAgree() {
    Wheel w;
    w.speed = 0.002f;
    w.turns_after = 2;
    const Run r(w);
    CHECK(r.result == Result::kUnknown && r.c.sign() == 0 && r.c.disagreed());
    CHECK(r.pushes == 3 && r.force == 0);
}

void SlowButSeen() {
    Wheel w;
    w.friction = 3;
    w.speed = 0.0001f;  // by the end of the push: past what can be told, short of "clearly"
    const Run r(w);
    CHECK(r.result == Result::kFound && r.c.sign() == 1 && r.pushes == 3);
    CHECK(r.pushed_ms >= 3 * kPushMs);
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

// The wheel's own spring, tried after a constant force has moved it.
struct SpringRun {
    SpringCheck c;
    SpringCheck::Result result = SpringCheck::Result::kRunning;
    int force = 0, pushes = 0, strongest = 0;
    float targets[4] = {};

    SpringRun(Wheel w, int percent) {
        float target = 0.0f;
        c.Start(0, w.pos, percent);
        for (int64_t now = 4; now < 60000 && result == SpringCheck::Result::kRunning; now += 4) {
            if (w.spring && force > w.friction) w.pos += (target > w.pos ? 1.0f : -1.0f) * w.speed * float(force - w.friction);
            w.pos += w.hand;
            const SpringCheck::Out out = c.Tick(now, w.pos, true);
            if (out.set) {
                force = out.percent;
                target = out.target;
                if (force && pushes < 4) targets[pushes++] = target;
                if (force > strongest) strongest = force;
            }
            result = out.result;
        }
    }
};

void Spring() {
    using R = SpringCheck::Result;
    Wheel good;
    good.pos = -0.057f;
    const SpringRun yes(good, 10);
    CHECK(yes.result == R::kAnswers && yes.pushes == 1 && yes.strongest == 10 && yes.force == 0);
    CHECK(yes.targets[0] > good.pos);
    Wheel deaf = good;
    deaf.spring = false;
    const SpringRun no(deaf, 10);
    CHECK(no.result == R::kSilent && no.pushes == 2 && no.strongest == 10 && no.force == 0);
    CHECK(no.targets[0] > deaf.pos && no.targets[1] < deaf.pos);
    Wheel near_end;
    near_end.pos = 0.8f;
    CHECK(SpringRun(near_end, 10).targets[0] < 0.8f);
    Wheel turned;
    turned.hand = -0.001f;
    const SpringRun hand(turned, 10);
    CHECK(hand.result == R::kUnknown && hand.pushes == 0);
    CHECK(SpringRun(good, 0).pushes == 0);
    // Stopped while pushing: the push ends on that tick.
    SpringCheck c;
    c.Start(0, 0.0f, 10);
    int64_t now = 0;
    while (!c.Tick(now += 4, 0.0f, true).set && now < 5000) {}
    const SpringCheck::Out out = c.Tick(now += 4, 0.0f, false);
    CHECK(out.set && out.percent == 0 && out.result == R::kLater);
}

void Unanswered() {
    Wheel dead;
    dead.friction = 100;
    CHECK(Run(dead).c.unanswered());
    CHECK(Run(dead, true).c.unanswered());
    Wheel hand;
    hand.one_way = true;
    hand.speed = 0.002f;
    CHECK(!Run(hand).c.unanswered());
    Wheel held;
    held.hand = -0.001f;  // never still: nothing was asked of it
    CHECK(!Run(held).c.unanswered());
    CHECK(!Run(Wheel{}).c.unanswered());
}

void TimedPush() {
    CHECK(NudgeDurationUs(0) == 400000 && NudgeDurationUs(1000) == 400000 && NudgeDurationUs(400000) == 400000);
    CHECK(NudgeDurationUs(1000000) == 1000000 && NudgeDurationUs(0xFFFFFFFFu) == 2000000);
}

void WhoCentres() {
    CHECK(CentringByWheel(true, "auto", false) && !CentringByWheel(true, "auto", true));
    CHECK(CentringByWheel(true, "native", true) && !CentringByWheel(true, "own", false));
    CHECK(!CentringByWheel(false, "native", false) && !CentringByWheel(false, "auto", false));
}

void Entries() {
    const std::vector<std::string> two = {"\\\\?\\hid#x&col02#1", "\\\\?\\HID#X&COL01#1"};
    CHECK((EntryOrder(two, "\\\\?\\HID#x&col01#1") == std::vector<int>{1, 0}));
    CHECK((EntryOrder(two, "") == std::vector<int>{0, 1}));
    CHECK((EntryOrder(two, "elsewhere") == std::vector<int>{0, 1}));
    CHECK((EntryOrder({"", ""}, "") == std::vector<int>{0, 1}));
}

// The checks as the engine chains them, over the entries of one made-up wheel: it ends on an entry that moves it, or
// with the usual direction, never with nothing.
struct Chain {
    int entry = 0, reopened = 0, retries = 2, checks = 0, sign = 0;
    bool assumed = false;
    explicit Chain(const std::vector<Wheel>& entries) {
        while (checks < 20 && !sign && !assumed) {
            ++checks;
            const Run r(entries[size_t(entry)]);
            if (r.result == Result::kFound) {
                sign = r.c.sign();
                break;
            }
            switch (AfterNoDirection(r.c.unanswered(), reopened, int(entries.size()), retries)) {
                case Next::kReopen:
                    ++reopened;
                    entry = (entry + 1) % int(entries.size());
                    break;
                case Next::kRetry: --retries; break;
                case Next::kStop: assumed = true; break;
            }
        }
    }
};

void EndsInForce() {
    Wheel alive, dead, held;
    dead.friction = 1000;
    held.hand = -0.001f;
    const Chain other({dead, alive});  // the first entry accepts everything and moves nothing
    CHECK(other.sign == 1 && other.entry == 1 && other.checks == 2 && !other.assumed);
    const Chain none({dead, dead});
    CHECK(none.assumed && none.reopened == 1 && none.checks == 4);
    const Chain single({dead});
    CHECK(single.assumed && single.reopened == 1 && single.checks == 4);
    const Chain hand({held});
    CHECK(hand.assumed && hand.reopened == 0 && hand.checks == 3);
    const Chain fine({alive});
    CHECK(fine.sign == 1 && fine.checks == 1 && fine.reopened == 0);
}

void Words() {
    CHECK(std::strstr(ReportText(Report::kWorking, true, 0), "strength is 0") != nullptr);
    CHECK(std::strstr(ReportText(Report::kBusy, true, 0), "strength") == nullptr);
    CHECK(ReportText(Report::kCentringOnly, true, 70, 0) == ReportText(Report::kNoDirection, true, 70, 0));
    CHECK(std::strstr(ReportText(Report::kStopped, true), "Close this window") != nullptr);
    CHECK(ReportArmed(true, 1) == Report::kWorking && ReportArmed(false, -1) == Report::kWorking);
    CHECK(ReportArmed(true, 0) == Report::kCentringOnly && ReportArmed(false, 0) == Report::kNoDirection);
    for (int i = 0; i <= int(Report::kRunaway); ++i) {
        CHECK(std::strlen(ReportText(Report(i), true)) > 0);
        CHECK(std::strstr(ReportText(Report(i), false), "turned off") != nullptr);
        for (int j = 0; j < i; ++j) CHECK(std::strcmp(ReportText(Report(i), true), ReportText(Report(j), true)) != 0);
    }
}

// ---------------------------------------------------------------------------
// The game's effects added up (wheel_ffb_mix.h), in the shapes the game sends them.
// ---------------------------------------------------------------------------

struct Game {
    Mirror mirror;
    MixIn in;
    void Write(int id, int type, int dur, int magnitude, int period = 0, bool update = false) {
        int32_t w[kEffectWords] = {};
        w[0] = id, w[1] = type, w[4] = dur, w[11] = magnitude, w[14] = period;
        WriteEffect(mirror, w, update, in.now_ms);
    }
    void Spring(int id, int coef, int sat) {
        int32_t w[kEffectWords] = {};
        w[0] = id, w[1] = 8, w[4] = -1, w[12] = w[13] = coef, w[14] = w[15] = sat;
        WriteEffect(mirror, w, false, in.now_ms);
    }
    void Play(int id) { StartEffect(mirror, id, in.now_ms); }
    void Stop(int id) { StopEffect(mirror, id); }
    Mix Now() { return GatherMix(mirror, in); }
};

bool Near(float a, float b) { return std::fabs(a - b) < 0.006f; }

void GameLevels() {
    Game g;
    g.Write(1, 1, -1, -25);  // the pull against the tyres, its first step
    g.Play(1);
    CHECK(Near(g.Now().steady, -25.0f / 127) && g.Now().jolt == 0.0f);
    g.in.boost = 200;
    CHECK(Near(g.Now().steady, -50.0f / 127));
    g.Write(2, 1, 150, 127);  // a hit
    g.Play(2);
    CHECK(g.Now().jolt == 1.0f && Near(g.Now().steady, -50.0f / 127));
    g.in.now_ms += 151;
    CHECK(g.Now().jolt == 0.0f);
}

// A step is eased, and is all but there within a tenth of a second.
void Smoothed() {
    float level = 0.0f;
    for (int i = 0; i < 10; ++i) level = Smooth(level, 0.2f, 0.004f);
    CHECK(level > 0.11f && level < 0.14f);  // 40 ms: about two thirds
    for (int i = 0; i < 15; ++i) level = Smooth(level, 0.2f, 0.004f);
    CHECK(level > 0.17f && level < 0.2f);
    // A push that comes and goes faster than a frame stays small.
    float low = 1.0f, high = -1.0f;
    for (int i = 0; i < 400; ++i) {
        level = Smooth(level, (i / 8) % 2 ? 0.2f : -0.2f, 0.004f);
        if (i > 100) low = std::fmin(low, level), high = std::fmax(high, level);
    }
    CHECK(high - low < 0.2f && high > 0.0f && low < 0.0f);
}

// The game rounds the pull down to a fifth before it sends it (25 of 127): a corner that hovers around three
// fifths makes it go to and fro, and nothing at all comes through below one fifth. The value before the rounding is
// played instead.
void PullUnrounded() {
    Game g;
    g.Write(1, 1, -1, -76);
    g.Play(1);
    CHECK(Near(g.Now().steady, -76.0f / 127));  // without the value, what was sent
    for (int pull : {0, 1, 7, 19, 59, 61, -33, 100}) {
        g.in.pull = pull;
        CHECK(Near(g.Now().steady, -pull / 100.0f));
    }
    g.in.pull = 140;
    CHECK(g.Now().steady == -1.0f);
    g.in.pull = 30, g.in.boost = 200;
    CHECK(Near(g.Now().steady, -0.6f));
    g.Write(2, 1, 150, 127);  // a hit is as sent
    g.Play(2);
    CHECK(g.Now().jolt == 1.0f);
    g.Stop(1);  // the game stopped the effect: nothing, whatever it last worked out
    CHECK(g.Now().steady == 0.0f);
}

void Rumble() {
    for (int boost : {100, 200, 500}) {
        Game g;
        g.in.boost = boost;
        g.Write(6, 3, -1, 127, 100);  // the roughest road
        g.Play(6);
        float road = 0.0f;
        for (g.in.now_ms = 0; g.in.now_ms < 200; g.in.now_ms += 5) road = std::fmax(road, std::fabs(g.Now().rumble));
        CHECK(Near(road, kRoadRumble));
        g.in.now_ms = 0;
        g.Write(4, 3, 150, 127, 75);  // a hit on top
        g.Play(4);
        CHECK(Near(g.Now().rumble, kHitRumble));
    }
    Game g;
    g.Write(6, 3, -1, 6, 100);  // a light road is left as the game sends it
    g.Play(6);
    CHECK(Near(g.Now().rumble, 6.0f / 127));
    CHECK(kHitRumble >= 2 * kRoadRumble);
}

// Everything the game stops is started again after a jump or a pause; a hit it did not write again stays over.
void HitNotReplayed() {
    Game g;
    g.Write(4, 3, 150, 127, 75);
    g.Write(1, 1, -1, 25);
    g.Play(4), g.Play(1);
    g.in.now_ms = 5000;
    g.Stop(4), g.Stop(1);
    g.Play(4), g.Play(1);
    CHECK(g.Now().rumble == 0.0f && !g.Now().periodic);
    CHECK(Near(g.Now().steady, 25.0f / 127));  // the endless one comes back
    // The next bare start is a hit with the same numbers as the last: it plays.
    g.Play(4);
    CHECK(g.Now().periodic);
    g.in.now_ms += 1000;
    g.Stop(4);
    g.Play(4);
    CHECK(!g.Now().periodic);
    // A new hit is written, then played.
    g.Write(4, 3, 150, 127, 75, true);
    g.Play(4);
    CHECK(g.Now().periodic);
    // And one that is played again without ever having been stopped plays.
    g.in.now_ms += 1000;
    CHECK(!g.Now().periodic);
    g.Play(4);
    CHECK(g.Now().periodic);
}

void NotDriven() {
    Game g;
    g.Write(1, 1, -1, 100);
    g.Write(6, 3, -1, 100, 100);
    g.Write(2, 1, 150, 50);
    g.Spring(0, 114, 100);
    g.Play(1), g.Play(6), g.Play(2), g.Play(0);
    g.in.car_driven = false;
    const Mix m = g.Now();
    CHECK(m.steady == 0.0f && m.rumble == 0.0f && !m.periodic);
    CHECK(m.jolt > 0.3f && m.spring.on);
    g.in.car_driven = true;
    CHECK(g.Now().steady > 0.7f && g.Now().periodic);
}

void Centring() {
    Game g;
    g.in.speed_ms = 30.0f;
    CHECK(g.Now().spring.on && Near(g.Now().spring.sat, 0.4f) && g.Now().damper.on);
    g.in.speed_ms = 0.0f;
    CHECK(Near(g.Now().spring.sat, 0.4f * 0.35f));
    g.Spring(0, 114, 26);  // the game's own, weak: ours adds nothing to it
    g.Play(0);
    g.in.speed_ms = 30.0f;
    Mix m = g.Now();
    CHECK(Near(m.spring.sat, 26.0f / 255) && Near(m.spring.k, 114.0f / 127) && !m.damper.on);
    g.in.boost = 200;
    CHECK(Near(g.Now().spring.sat, 52.0f / 255));
    g.Stop(0);
    CHECK(Near(g.Now().spring.sat, 0.4f));
    g.in.centring = 0;
    CHECK(!g.Now().spring.on);
}

// ---------------------------------------------------------------------------
// The safety of the game's pushes: a soft start, and a wheel running to full lock.
// ---------------------------------------------------------------------------

void StartsSoftly() {
    SoftStart s;
    CHECK(s.Apply(0.0f, 5.0f) == 0.0f);  // time with no push does not count
    float share = 0.0f;
    for (int i = 0; i < 1250; ++i) share = s.Apply(0.8f, 0.004f);  // 5 s
    CHECK(share > 0.49f && share < 0.51f);
    for (int i = 0; i < 1300; ++i) share = s.Apply(-0.8f, 0.004f);
    CHECK(share == 1.0f);
}

// Plays a turn of the wheel: from `from` to `to` over `travel_ms`, then held, with the game pushing `level`.
bool Turn(Runaway& r, int64_t& now, float to, int travel_ms, float level, float speed = 20.0f, int hold_ms = 600) {
    bool cut = false;
    for (int t = 0; t <= travel_ms + hold_ms; t += 4, now += 4) {
        const float pos = t >= travel_ms ? to : to * t / travel_ms;
        cut = r.Feed(now, level, pos, speed) || cut;
    }
    return cut;
}

void RunsAway() {
    for (float side : {1.0f, -1.0f}) {  // the wheel goes one way while the game pushes back towards the middle
        Runaway r;
        int64_t now = 0;
        CHECK(Turn(r, now, side, 500, -0.6f * side, 30.0f));
        CHECK(r.trips() == 1);
        CHECK(r.Feed(now += 4, -0.6f * side, side, 30.0f));  // stays off at the stop
        CHECK(r.Feed(now += 500, -0.6f * side, 0.0f, 30.0f));  // and for a second at least
        CHECK(!r.Feed(now += 1000, 0.0f, 0.0f, 30.0f));
        CHECK(Turn(r, now, side, 500, -0.6f * side));
        CHECK(r.trips() == 2);
    }
    auto trips = [](float to, int travel, float level, float speed, int hold = 600) {
        Runaway r;
        int64_t now = 0;
        return Turn(r, now, to, travel, level, speed, hold);
    };
    CHECK(!trips(1.0f, 500, -0.6f, 8.0f));    // a donut
    CHECK(!trips(0.7f, 400, -0.6f, 30.0f));   // a hard corner short of the stop
    CHECK(!trips(1.0f, 400, 0.6f, 30.0f));    // opposite lock: the game pushes the way the wheel went
    CHECK(!trips(1.0f, 400, -0.1f, 30.0f));   // too weak a push to be the cause
    CHECK(!trips(1.0f, 400, -0.6f, 30.0f, 100));  // to the stop and straight back
    Runaway r;  // a wall: the wheel is thrown to and fro
    int64_t now = 0;
    bool cut = false;
    for (int i = 0; i < 500; ++i, now += 4) cut = r.Feed(now, i % 20 < 10 ? 1.0f : -1.0f, i % 60 < 30 ? 1.0f : -1.0f, 30.0f) || cut;
    CHECK(!cut);
}

void AfterARunaway() {
    CHECK(kUsualSign == -1);
    // Turning in slowly and staying at the stop: cut after a second there, at any speed, and not counted.
    for (const float speed : {30.0f, 3.0f}) {
        Runaway r;
        int64_t now = 0;
        CHECK(!Turn(r, now, 1.0f, 2500, -0.6f, speed, 700));
        CHECK(Turn(r, now, 1.0f, 0, -0.6f, speed, 200));
        CHECK(r.trips() == 0);
        CHECK(!r.Feed(now += 1500, -0.6f, 0.3f, speed));  // back from the stop
    }
    // Nothing on the wheel, nothing to blame.
    Runaway idle;
    int64_t at = 0;
    bool cut = false;
    for (int t = 0; t < 3000; t += 4, at += 4) {
        cut = idle.Feed(at, -0.6f, std::fmin(1.0f, t / 500.0f), 30.0f, false) || cut;
    }
    CHECK(!cut && idle.trips() == 0);
    // Often: only the sixth within half a minute.
    for (const int gap : {2000, 8000}) {
        Runaway r;
        int64_t now = 0;
        for (int i = 1; i <= Runaway::kMany; ++i) {
            CHECK(!r.Often(now));
            CHECK(Turn(r, now, 1.0f, 500, -0.6f));
            r.Feed(now += 1500, 0.0f, 0.0f, 20.0f);
            now += gap;
        }
        CHECK(r.Often(now - gap) == (gap == 2000));
    }
    // Held low in a quarter of a second and back the same way, never in one step; to nothing only when off for good.
    Cap cap;
    CHECK(cap.Apply(false, false, 0.004f) == 1.0f);
    float share = 1.0f, step = 0.0f;
    for (int i = 0; i < 70; ++i) {
        const float next = cap.Apply(true, false, 0.004f);
        step = std::fmax(step, share - next);
        share = next;
    }
    CHECK(Near(share, Cap::kLow) && step < 0.02f);
    for (int i = 0; i < 31; ++i) share = cap.Apply(false, false, 0.004f);
    CHECK(share > 0.5f && share < 0.65f);
    for (int i = 0; i < 40; ++i) share = cap.Apply(false, false, 0.004f);
    CHECK(share == 1.0f);
    for (int i = 0; i < 100; ++i) share = cap.Apply(false, true, 0.004f);
    CHECK(share == 0.0f);
    // Without the slow rule a wheel held at the stop, however it got there slowly, is left alone.
    Runaway held;
    int64_t when = 0;
    bool low = false;
    for (int t = 0; t < 5000; t += 4, when += 4) low = held.Feed(when, -0.6f, std::fmin(1.0f, t / 2000.0f), 20.0f, true, false) || low;
    CHECK(!low);
    CHECK(std::strstr(ReportText(Report::kAssumed, true, 0), "strength is 0") != nullptr);
}

}  // namespace

int main() {
    StrongBase();
    OtherWheelsStopAt18();
    GearedWheel();
    WhichWheels();
    Strength();
    PushesMustAgree();
    ThirdPushMustAgree();
    SlowButSeen();
    NoisyWheel();
    HeldBack();
    BeingTurned();
    Output();
    Spring();
    Unanswered();
    TimedPush();
    WhoCentres();
    Words();
    GameLevels();
    Smoothed();
    PullUnrounded();
    Rumble();
    HitNotReplayed();
    NotDriven();
    Centring();
    StartsSoftly();
    RunsAway();
    AfterARunaway();
    Entries();
    EndsInForce();
    std::printf(g_failed ? "%d check(s) failed\n" : "wheel_ffb_test: passed\n", g_failed);
    return g_failed ? 1 : 0;
}
