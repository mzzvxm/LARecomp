// Host check of the priority-send rule (net_sync_priority.h). Build larecomp_net_sync_priority_test and run it;
// exit 0 = passed.
#include "net_sync_priority.h"

#include <cmath>
#include <cstdio>
#include <limits>

namespace {
using namespace larecomp::net_sync;
int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::printf("FAIL: %s\n", what);
    }
}

Sent SentAt(float t, Vec3 p, Vec3 v, uint16_t f = 0) {
    Sent s;
    s.valid = true;
    s.time = t;
    s.pos = p;
    s.vel = v;
    s.flags = f;
    return s;
}
Now NowAt(float t, Vec3 p, Vec3 v, float dist = 30.0f, uint16_t f = 0) {
    Now n;
    n.time = t;
    n.pos = p;
    n.vel = v;
    n.distance = dist;
    n.flags = f;
    return n;
}
}  // namespace

int main() {
    const Tuning tune;
    const Vec3 v20{20, 0, 0};

    // Straight line at constant speed: the other game's copy is exactly right, nothing to send.
    const Sent s0 = SentAt(10.0f, {0, 0, 0}, v20);
    Check(Decide(s0, NowAt(10.2f, {4, 0, 0}, v20), tune) == Reason::kNone, "constant velocity needs no send");
    Check(Decide(s0, NowAt(11.0f, {20, 0, 0}, v20), tune) == Reason::kNone, "a second of straight driving needs no send");

    // Never sent: the game's own timer decides.
    Check(Decide(Sent{}, NowAt(10.2f, {99, 0, 0}, v20), tune) == Reason::kNone, "unsent state is left to the game");

    // Hard brake: the car stops, the copy keeps going. The velocity limit trips first.
    Check(Decide(s0, NowAt(10.06f, {1.0f, 0, 0}, {5, 0, 0}), tune) == Reason::kVelocity ||
              Decide(s0, NowAt(10.06f, {1.0f, 0, 0}, {5, 0, 0}), tune) == Reason::kPosition,
          "a hard brake is sent");

    // Collision: speed*0.08 and a sideways kick.
    Check(Decide(s0, NowAt(10.1f, {2.0f, 0.1f, 0}, {1.6f, 7.0f, 0}), tune) == Reason::kVelocity,
          "a collision (velocity change) is sent");

    // Respawn: the position jumps 90 m.
    Check(Decide(s0, NowAt(10.1f, {80, -40, 0}, v20), tune) == Reason::kPosition, "a respawn (position jump) is sent");

    // Slow drift in position only, below the limit then above it.
    Check(Decide(s0, NowAt(10.2f, {4.2f, 0, 0}, v20), tune) == Reason::kNone, "0.2 m of drift is below the limit");
    Check(Decide(s0, NowAt(10.2f, {4.4f, 0, 0}, v20), tune) == Reason::kPosition, "0.4 m of drift is sent");

    // Hard minimum interval: the same break right after a send is not sent again before 50 ms.
    Check(Decide(s0, NowAt(10.03f, {80, -40, 0}, {0, 0, 0}), tune) == Reason::kNone, "no second send within 50 ms");
    Check(Decide(s0, NowAt(10.0f, {80, -40, 0}, {0, 0, 0}), tune) == Reason::kNone, "no send in the same instant");
    Check(Decide(s0, NowAt(10.05f, {80, -40, 0}, {0, 0, 0}), tune) == Reason::kPosition, "send allowed at exactly 50 ms");

    // Distance scaling: 0.6 m of drift matters to a car 30 m away, not to one 400 m away (limit 1 m there).
    Check(Decide(s0, NowAt(10.2f, {4.6f, 0, 0}, v20, 30.0f), tune) == Reason::kPosition, "0.6 m near: sent");
    Check(Decide(s0, NowAt(10.2f, {4.6f, 0, 0}, v20, 400.0f), tune) == Reason::kNone, "0.6 m at 400 m: not sent");
    Check(Decide(s0, NowAt(10.2f, {5.2f, 0, 0}, v20, 10000.0f), tune) == Reason::kPosition,
          "the scale stops at 4x even for an unknown distance (10000)");

    // Clock going backwards, NaN: no send, no crash.
    Check(Decide(s0, NowAt(5.0f, {80, 0, 0}, v20), tune) == Reason::kNone, "a clock that went back sends nothing");
    const float nan = std::numeric_limits<float>::quiet_NaN();
    Check(Decide(s0, NowAt(nan, {80, 0, 0}, v20), tune) == Reason::kNone, "NaN time sends nothing");
    Check(Decide(s0, NowAt(10.2f, {nan, 0, 0}, v20), tune) == Reason::kNone, "NaN position sends nothing");
    Check(Decide(s0, NowAt(10.2f, {4, 0, 0}, v20, nan), tune) == Reason::kNone, "NaN distance counts as near, not as a send");

    // Event bits (off by default).
    Tuning ev = tune;
    ev.event_mask = 0x10;
    Check(Decide(s0, NowAt(10.1f, {2, 0, 0}, v20, 30.0f, 0x10), ev) == Reason::kEvent, "a new masked flag bit is sent");
    const Sent s_flag = SentAt(10.0f, {0, 0, 0}, v20, 0x10);
    Check(Decide(s_flag, NowAt(10.1f, {2, 0, 0}, v20, 30.0f, 0x10), ev) == Reason::kNone, "a bit already sent is not sent again");
    Check(Decide(s0, NowAt(10.1f, {2, 0, 0}, v20, 30.0f, 0x10), tune) == Reason::kNone, "the mask is off by default");

    // Flood bound: a car that fails the test on every frame still goes out at most 20 times a second to one peer.
    {
        Sent s = SentAt(0.0f, {0, 0, 0}, {0, 0, 0});
        int sends = 0;
        for (int i = 1; i <= 600; ++i) {  // 10 s of 60 Hz frames, a car 10 m off its straight line on every other frame
            const float t = static_cast<float>(i) / 60.0f;
            const Now n = NowAt(t, {static_cast<float>(i) * 5.0f, (i % 2) ? 10.0f : 0.0f, 0}, {300, 0, 0});
            if (Decide(s, n, tune) != Reason::kNone) {
                ++sends;
                s = SentAt(t, n.pos, n.vel);
            }
        }
        const float per_second = static_cast<float>(sends) / 10.0f;
        Check(per_second <= MaxSendsPerSecondPerPeer(tune) + 0.01f, "a car that always fails the test is capped at 20 sends a second");
        Check(per_second >= 14.0f, "and the cap is nearly reached (frame-quantised: 15 a second at 60 fps)");
        // 30 peers: the relay's limit_peer_pps (default 5000) counts every packet one player sends.
        const float pps = per_second * 30.0f;
        Check(pps <= 700.0f, "30 peers at the cap are 600 packets a second, far under limit_peer_pps 5000");
    }

    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
