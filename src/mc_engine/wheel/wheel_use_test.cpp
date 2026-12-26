// A check that needs no wheel: when a wheel counts for the game and when it takes over (wheel_use_core.h).
// Build: cmake --build <build dir> --target larecomp_wheel_use_test, then run it; exit 0 = passed.

#include <cmath>
#include <cstdio>

#include "wheel_use_core.h"

using namespace larecomp::wheel::use;

namespace {

int g_failed = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            ++g_failed;                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                               \
    } while (0)

Raw Rest(int steer = 40) {
    Raw r;
    r.steer = steer;
    r.pedal[0] = r.pedal[1] = r.pedal[2] = 32767;
    return r;
}

// Feeds one reading every 4 ms for `ms`.
bool Hold(Use& u, const Raw& r, int64_t& now, int ms) {
    for (int i = 0; i < ms; i += 4) u.Feed(r, now += 4);
    return u.used();
}

void TestNoiseAndRest() {
    Use u;
    int64_t now = 0;
    for (int i = 0; i < 5000; ++i) {
        Raw r = Rest(40 + (i % 2 ? 300 : -300));
        r.pedal[0] = 32767 - i % 500;
        u.Feed(r, now += 4);
    }
    CHECK(!u.used());
}

void TestLateFirstReport() {
    Use u;
    int64_t now = 0;
    CHECK(!Hold(u, Raw{}, now, 5000));       // nothing read yet
    CHECK(!Hold(u, Rest(-20000), now, 3000));  // the report arrives: turned wheel, pedals at rest
    Use v;  // the steering arrives first, the pedals later
    Raw r = Rest();
    r.pedal[0] = r.pedal[1] = r.pedal[2] = 0;
    CHECK(!Hold(v, r, now, 3000));
    CHECK(!Hold(v, Rest(), now, 3000));
}

void TestTurnedAtStartAndSelfCentring() {
    Use u;
    int64_t now = 0;
    // Opened turned, then the wheel turns itself to the middle.
    for (int s = 25000; s > 0; s -= 100) u.Feed(Rest(s), now += 4);
    CHECK(!Hold(u, Rest(40), now, 2000));
    CHECK(!Hold(u, Rest(1500), now, 200));  // not a clear turn
    CHECK(Hold(u, Rest(4000), now, 200));
    CHECK(Hold(u, Rest(40), now, 200));     // used stays used
    Use v;  // left turned and left alone
    CHECK(!Hold(v, Rest(-30000), now, 10000));
}

void TestPedals() {
    Use u;
    int64_t now = 0;
    Raw held = Rest();
    held.pedal[1] = -32768;  // at the far end from the start
    CHECK(!Hold(u, held, now, 10000));
    Use v;
    CHECK(!Hold(v, Rest(), now, 1500));
    Raw down = Rest();
    down.pedal[0] = 10000;
    CHECK(Hold(v, down, now, 100));
}

void TestButtonAndReconnect() {
    Use u;
    int64_t now = 0;
    CHECK(!Hold(u, Rest(), now, 100));
    Raw b = Rest();
    b.buttons = 1u << 12;  // a shifter gear or a button
    CHECK(Hold(u, b, now, 8));
    Use again;  // the wheel went away and came back
    CHECK(!again.used() && !Hold(again, b, now, 3000));  // the lever still where it was
    Raw h = b;
    h.hat = 1;
    CHECK(Hold(again, h, now, 8));
}

void TestStill() {
    Use u;
    int64_t now = 0;
    CHECK(!u.StillFor(0, now));
    Hold(u, Rest(), now, 1100);
    CHECK(u.StillFor(1000, now));
    Hold(u, Rest(9000), now, 100);
    CHECK(!u.StillFor(1000, now));
}

void TestModes() {
    CHECK(!Counts("auto", false, false, false));
    CHECK(Counts("auto", true, false, false));
    CHECK(Counts("auto", false, true, false));
    CHECK(Counts("auto", false, false, true));
    CHECK(Counts("wheel", false, false, false));
    CHECK(!Counts("gamepad", true, true, true));
}

void TestFeedbackAtOnce() {
    CHECK(FeedbackAtOnce(false, false, false, false));  // a wheel the game always found
    CHECK(!FeedbackAtOnce(false, false, false, true));  // a listed one, only plugged in
    CHECK(FeedbackAtOnce(false, false, true, true));    // its owner set it up
    CHECK(FeedbackAtOnce(false, true, false, true));
    CHECK(FeedbackAtOnce(true, false, false, true));
    CHECK(!SetUpKey("name") && !SetUpKey("setup"));  // what a no to the setup leaves behind
    CHECK(SetUpKey("steer_axis") && SetUpKey("button.0"));
}

void TestHandover() {
    Handover h;
    h.Switched(0.8f, 0.0f, 0.0f, 1000);  // left turned when it switched
    h.Feed(0.8f, 0.0f, 0.0f, 1004);
    CHECK(!h.Busy(1004));  // nobody on it: the gamepad may take over
    CHECK(!h.Claimed(0.8f, 0.0f, 0.0f));
    h.Feed(0.6f, 0.0f, 0.0f, 2000);
    CHECK(h.Busy(2500));
    CHECK(!h.Busy(3100));  // turned away and left there
    CHECK(h.Claimed(0.6f, 0.0f, 0.0f));
    h.Switched(0.0f, 1.0f, 0.0f, 5000);  // a pedal held by something
    CHECK(!h.Claimed(0.0f, 1.0f, 0.0f));
    CHECK(!h.PedalDown(1.0f, 0.0f));  // so it does not keep the gamepad out
    CHECK(!h.PedalDown(0.0f, 0.0f));
    CHECK(h.PedalDown(1.0f, 0.5f));   // a foot on the brake does
    CHECK(h.Claimed(0.0f, 1.0f, 0.5f));
}

// A pedal set plugged in later (its rest arrives as a change from 0) is not the player using the wheel.
void TestRebase() {
    Use u;
    int64_t now = 0;
    Raw r = Rest();
    Hold(u, r, now, 1500);
    u.Rebase(uint64_t(1) << 32, uint64_t(1) << 32, 0b011);  // came back with a lever down
    r.pedal[0] = r.pedal[1] = 0;
    r.buttons = uint64_t(1) << 32;
    CHECK(!u.Feed(r, now += 4));
    r.pedal[0] = r.pedal[1] = -32768;
    CHECK(!u.Feed(r, now += 4));
    u.Rebase(uint64_t(1) << 32, 0, 0b011);  // pulled out
    r.pedal[0] = r.pedal[1] = 0;
    r.buttons = 0;
    CHECK(!u.Feed(r, now += 4));
    r.pedal[0] = -32768;
    u.Feed(r, now += 4);
    r.pedal[0] = 32767;
    CHECK(u.Feed(r, now += 4));
}

}  // namespace

// The game's own rule, as its code has it: it looks at the controllers when told the devices changed (and once at
// start), and has force feedback only if it saw a wheel then.
struct Game {
    bool changed = true, forces = false;
    void Frame(bool wheel_now) {
        if (changed) forces = wheel_now;
        changed = false;
    }
};

void LateWheel() {
    for (const bool telling : {false, true}) {
        Use use;
        GameLook look;
        Game game;
        uint32_t arrivals = 0;
        bool present = false;
        const auto frame = [&](std::string_view mode, int steer, int64_t now) {
            const bool counts = Counts(mode, use.Feed(Raw{steer}, now), false, false);
            if (counts && !present) ++arrivals;
            present = counts;
            if (telling && look.Again(arrivals, present, true)) game.changed = true;
            game.Frame(present);
        };
        int64_t now = 0;
        for (; now < 5000; now += 16) frame("auto", 1000, now);  // plugged in, nobody has turned it
        CHECK(!present && !game.forces);
        for (; now < 6000; now += 16) frame("auto", 9000, now);  // turned
        CHECK(present && game.forces == telling);
    }
    // wheel_mode "wheel" counts at once, so the first look sees it.
    Game game;
    game.Frame(Counts("wheel", false, false, false));
    CHECK(game.forces);
    // Not before the game has started its force feedback, not twice for one arrival, again after a new one.
    GameLook look;
    CHECK(!look.Again(1, true, false) && !look.Again(1, false, true));
    CHECK(look.Again(1, true, true) && !look.Again(1, true, true) && look.Again(2, true, true));
    CHECK(!GameLook().Again(0, true, true));
}

// The wheel turned slowly through the middle must reach the car as smoothly as it was turned, on both of the game's
// reads: as a pad's stick, with a dead zone of 5% taken off, and as a wheel, with none.
// What the game makes of the trigger it is given, on each path, before the vehicle's pedal curve.
float GamesPedal(float trigger, float zone, bool wheel_path) {
    const int byte = int(std::lround(trigger * 255.0f));
    float v = wheel_path ? std::fmin(1.0f, byte * 256 / 63000.0f) : byte / 255.0f;
    if (!wheel_path) v = v > kTriggerReadZone ? (v - kTriggerReadZone) / (1.0f - kTriggerReadZone) : 0.0f;
    return v > zone ? (v - zone) / (1.0f - zone) : 0.0f;
}

void Pedals() {
    for (const float zone : {0.2f, 0.1f}) {
        for (const bool wheel_path : {false, true}) {
            const auto car = [&](float v) { return GamesPedal(PedalLift(v, zone, wheel_path), zone, wheel_path); };
            CHECK(car(0.0f) == 0.0f && car(0.045f) == 0.0f);  // rest play
            CHECK(car(0.06f) > 0.0f && car(0.06f) < 0.02f);
            CHECK(car(1.0f) == 1.0f);
            float last = car(0.05f), largest = 0.0f;
            for (int i = 51; i <= 1000; ++i) {
                const float now = car(i * 0.001f);
                CHECK(now >= last);
                largest = std::fmax(largest, now - last);
                CHECK(std::fabs(now - (i * 0.001f - kPedalRest) / (1.0f - kPedalRest)) < 0.01f);  // even
                last = now;
            }
            CHECK(largest < 0.008f);  // one step of the trigger's byte
        }
    }
    CHECK(PedalLift(0.5f, -1.0f, true) == PedalLift(0.5f, 0.2f, true));  // a zone that makes no sense
}

void PedalsThatRestOff() {
    PedalZero off;
    CHECK(off.Apply(0.12f) == 0.0f && off.Apply(0.125f) < kPedalRest);  // its rest is nothing
    CHECK(off.Apply(1.0f) == 1.0f && off.Apply(0.56f) > 0.49f && off.Apply(0.56f) < 0.51f);
    PedalZero held;  // down when the wheel appears
    CHECK(held.Apply(1.0f) == 1.0f);
    CHECK(held.Apply(0.6f) > 0.4f);
    CHECK(held.Apply(0.0f) == 0.0f && held.Apply(0.6f) == 0.6f);  // let go once: its own again
    PedalZero later;
    CHECK(later.Apply(0.0f) == 0.0f && later.Apply(0.2f) == 0.2f);  // a press is not taken for the rest
}

void LeverInReverse() {
    LeverReverse lever;
    float gas = 0.0f, brake = 0.0f;
    const auto feed = [&](bool r, bool fresh, float forward, float g, float b) {
        gas = g, brake = b;
        lever.Apply(r, fresh, forward, &gas, &brake);
    };
    feed(true, true, 15.0f, 0.5f, 0.0f);  // R taken at speed: nothing changes until the car has stood
    CHECK(gas == 0.5f && brake == 0.0f);
    feed(true, true, 0.3f, 0.7f, 0.0f);  // standing: the gas goes to the input that reverses
    CHECK(gas == 0.0f && brake == 0.7f);
    feed(true, true, -0.3f, 0.0f, 1.0f);  // standing on the brake drives nowhere
    CHECK(gas == 0.0f && brake == 0.0f);
    feed(true, true, 0.0f, 0.8f, 0.25f);  // both pedals: the brake is taken off the gas
    CHECK(gas == 0.0f && brake == 0.8f - 0.25f);
    feed(true, true, 0.0f, 0.8f, 1.0f);  // and holds the car when it is pressed harder
    CHECK(gas == 0.0f && brake == 0.0f);
    feed(true, true, -4.0f, 0.8f, 0.25f);  // backing on both: the drive is less by the brake
    CHECK(gas == 0.25f && brake == 0.8f - 0.25f);
    feed(true, true, -4.0f, 0.7f, 0.0f);  // backing
    CHECK(gas == 0.0f && brake == 0.7f);
    feed(true, true, -4.0f, 0.0f, 0.9f);  // braking while backing
    CHECK(gas == 0.9f && brake == 0.0f);
    feed(true, true, 3.0f, 0.8f, 0.6f);  // pushed forwards: the brake brakes, the gas waits
    CHECK(gas == 0.0f && brake == 0.6f);
    feed(true, false, -4.0f, 0.7f, 0.1f);  // the car is not known: as they are
    CHECK(gas == 0.7f && brake == 0.1f);

    feed(false, true, -4.0f, 0.0f, 0.9f);  // out of R while still backing: the brake still brakes
    CHECK(gas == 0.9f && brake == 0.0f);
    feed(false, true, -3.0f, 0.6f, 0.2f);  // and so does the gas, or whichever is pressed harder
    CHECK(gas == 0.6f && brake == 0.0f);
    feed(false, true, -3.0f, 0.0f, 0.0f);  // feet off, then the brake again
    feed(false, true, -3.0f, 0.0f, 0.9f);
    CHECK(gas == 0.9f && brake == 0.0f);
    feed(true, true, -3.0f, 0.7f, 0.0f);  // the lever pushed back into R: gas backs again
    CHECK(gas == 0.0f && brake == 0.7f);
    feed(false, true, -3.0f, 0.0f, 0.8f);
    CHECK(gas == 0.8f && brake == 0.0f);
    feed(false, true, -0.5f, 0.0f, 0.8f);  // stopped with the brake still down: it does not start backing again
    CHECK(gas == 0.0f && brake == 0.0f);
    feed(false, true, -2.0f, 0.0f, 0.8f);  // rocks back with the pedal still down: braked, not driven backwards
    CHECK(gas == 0.8f && brake == 0.0f);
    feed(false, true, 0.0f, 0.5f, 0.8f);  // both pedals down on the spot: the brake holds
    CHECK(gas == 0.0f && brake == 0.0f);
    feed(false, true, 0.0f, 0.8f, 0.25f);  // more gas than brake: the difference drives forwards
    CHECK(gas == 0.8f - 0.25f && brake == 0.0f);
    feed(false, true, 0.0f, 0.0f, 0.0f);  // let go while standing
    feed(false, true, 0.0f, 0.0f, 0.8f);  // and the brake is the game's own again
    CHECK(gas == 0.0f && brake == 0.8f);

    feed(true, true, 0.0f, 0.0f, 0.0f);
    feed(false, true, -3.0f, 0.0f, 0.0f);  // rolling back with both feet off: still watched
    feed(false, true, -3.0f, 0.0f, 0.9f);
    CHECK(gas == 0.9f && brake == 0.0f);
    feed(false, true, 0.0f, 0.0f, 0.9f);  // stopped from that: held back too
    CHECK(gas == 0.0f && brake == 0.0f);
    feed(false, true, 6.0f, 0.0f, 0.9f);  // spun round and going forwards: the brake is the brake
    CHECK(gas == 0.0f && brake == 0.9f);
    feed(false, true, -4.0f, 0.0f, 0.9f);  // reversing by the brake alone, without the lever: untouched
    CHECK(gas == 0.0f && brake == 0.9f);

    feed(true, true, 0.0f, 0.0f, 1.0f);  // rowed through R on the spot with the brake held
    CHECK(gas == 0.0f && brake == 0.0f);
    feed(false, true, 0.0f, 0.0f, 1.0f);  // the car never backed: the brake is the brake at once
    CHECK(gas == 0.0f && brake == 1.0f);
    feed(true, true, -0.3f, 0.8f, 1.0f);  // the same with both pedals down, and a car not quite at rest
    CHECK(gas == 0.0f && brake == 0.0f);
    feed(false, true, -0.3f, 0.8f, 1.0f);
    CHECK(gas == 0.8f && brake == 1.0f);

    feed(true, true, -0.7f, 0.6f, 0.0f);  // a slow crawl backwards in R counts as having reversed
    feed(false, true, -0.7f, 0.0f, 1.0f);
    CHECK(gas == 0.0f && brake == 0.0f);
    feed(false, true, 0.0f, 0.0f, 0.0f);
    feed(true, true, 0.0f, 0.0f, 1.0f);  // and is forgotten once the pedals were given back
    feed(false, true, 0.0f, 0.0f, 1.0f);
    CHECK(gas == 0.0f && brake == 1.0f);
}

void ThroughTheMiddle() {
    constexpr float kZone = 0.05f, kStep = 0.001f;
    for (bool wheel_path : {false, true}) {
        const float lift = SteeringLift(kZone, wheel_path);
        auto car = [&](float x) {
            const float v = Lift(x, 0.0005f, lift);
            if (wheel_path) return v;
            const float a = std::fabs(v) - kZone;
            return a <= 0.0f ? 0.0f : std::copysign(a / (1.0f - kZone), v);
        };
        float last = car(-0.2f), largest = 0.0f;
        for (int i = -199; i <= 200; ++i) {
            const float now = car(i * kStep);
            largest = std::fmax(largest, std::fabs(now - last));
            last = now;
        }
        CHECK(largest < kStep * 1.6f);
        CHECK(std::fabs(car(0.002f) - 0.002f) < 0.0005f && std::fabs(car(-0.002f) + 0.002f) < 0.0005f);
    }
}

int main() {
    LateWheel();
    ThroughTheMiddle();
    Pedals();
    PedalsThatRestOff();
    LeverInReverse();
    // The gamepad keeps its own path, and force feedback still finds the wheel.
    CHECK(GameSeesWheel(true, false) && GameSeesWheel(false, true) && !GameSeesWheel(false, false));
    TestNoiseAndRest();
    TestLateFirstReport();
    TestTurnedAtStartAndSelfCentring();
    TestPedals();
    TestButtonAndReconnect();
    TestStill();
    TestModes();
    TestFeedbackAtOnce();
    TestHandover();
    TestRebase();
    if (g_failed) return 1;
    std::printf("wheel_use_test: passed\n");
    return 0;
}
