// Host test of boom_unturn_core.h against a model of the boom's position filter.
//   cmake --build <build dir> --target larecomp_boom_unturn_test, then run it (exit 0 = passed).
#include "mc_engine/camera/boom_unturn_core.h"

#include <cstdio>

namespace {
using namespace larecomp::camboom;
using larecomp::camorbit::V3;
namespace orbit = larecomp::camorbit;

int failed = 0;
void check(bool ok, const char* what, float got = 0.0f) {
    if (!ok) {
        std::printf("FAIL: %s (%g)\n", what, got);
        ++failed;
    }
}

struct View {
    float azimuth, elevation, radius;
};
View At(const V3& camera, const V3& pivot) {
    const V3 a = orbit::Sub(camera, pivot);
    return {std::atan2(a.x, a.z), std::atan2(a.y, orbit::HorizLen(a)), orbit::Len(a)};
}

// A car that drives and turns, the filter in its axes, then the mouse's turn, then a collision that may pull the camera in.
struct Boom {
    float kx = 0.75f, ky = 0.75f, kz = 0.75f;
    bool unturn = true;
    float pull = 1.0f;  // collision: the share of its distance the camera is left at
    float speed = 0.0f, yaw_rate = 0.0f;
    const V3 pivot{0.0f, 0.5f, 0.0f}, target{0.0f, 2.5f, 8.0f};
    Frame frame;
    float heading = 0.0f;
    V3 previous{};  // world
    Turn last;
    bool have = false;

    Boom() { previous = orbit::Add(frame.pos, ToWorld(frame, target)); }

    // Returns the finished camera in car axes.
    V3 Update(float yaw, float pitch) {
        heading += yaw_rate;
        frame.right = orbit::RotY({1, 0, 0}, heading);
        frame.back = orbit::RotY({0, 0, 1}, heading);
        frame.pos = orbit::Add(frame.pos, orbit::Scale(frame.back, -speed));
        if (unturn && have) previous = orbit::Add(previous, WithoutTurn(last, previous));
        const V3 p = ToCar(frame, orbit::Sub(previous, frame.pos));
        V3 now{p.x + (target.x - p.x) * kx, p.y + (target.y - p.y) * ky, p.z + (target.z - p.z) * kz};
        const V3 built = now;
        orbit::In in;
        in.pos = built;
        in.look = pivot;
        in.pivot = pivot;
        in.rig = 2;
        orbit::Params params;
        params.min_elev = -1.5f;
        params.max_elev = 1.5f;
        now = orbit::Apply(in, yaw, pitch, params).pos;
        last = {frame, pivot, built, now};
        have = true;
        now = orbit::Add(pivot, orbit::Scale(orbit::Sub(now, pivot), pull));
        previous = orbit::Add(frame.pos, ToWorld(frame, now));
        return now;
    }
};
}  // namespace

int main() {
    const View rest = At(Boom().target, Boom().pivot);
    const auto turned = [&](const View& v) { return std::remainder(v.azimuth - rest.azimuth, 6.2831853f); };

    {
        Boom feeds;  // the model of today: the turn comes back through the filter
        feeds.unturn = false;
        View v{};
        for (int i = 0; i < 40; ++i) v = At(feeds.Update(0.2f, 0.0f), feeds.pivot);
        check(turned(v) > 0.25f, "without the fix the view goes further than the mouse", turned(v));
    }
    for (float yaw : {0.02f, 0.2f, 1.57f, 3.0f, -2.0f}) {
        Boom b;
        for (int i = 0; i < 40; ++i) {
            const V3 camera = b.Update(yaw, 0.0f);
            const View v = At(camera, b.pivot);
            check(std::fabs(std::remainder(turned(v) - yaw, 6.2831853f)) < 1e-3f, "exactly the mouse's angle, from the first update", turned(v));
            check(std::fabs(v.radius - rest.radius) < 1e-2f, "at the boom's distance", v.radius);
        }
        const View back = At(b.Update(0.0f, 0.0f), b.pivot);
        check(std::fabs(turned(back)) < 1e-3f, "stops with the mouse: nothing left over", turned(back));
    }
    {
        Boom b;  // a driving, turning car, uneven axes, yaw and pitch, the view moving
        b.kx = 0.6f;
        b.ky = 0.9f;
        b.kz = 0.6f;
        b.speed = 0.6f;
        b.yaw_rate = 0.03f;
        Boom plain = b;  // the same drive with no mouse
        for (int i = 0; i < 120; ++i) {
            const float yaw = i < 60 ? 0.02f * i : 1.2f;
            const V3 with = b.Update(yaw, 0.0f), without = plain.Update(0.0f, 0.0f);
            const float d = std::remainder(At(with, b.pivot).azimuth - At(without, b.pivot).azimuth - yaw, 6.2831853f);
            check(std::fabs(d) < 0.01f, "the mouse's angle on top of the game's own swing", d);
        }
        const View up = At(b.Update(1.2f, 0.3f), b.pivot), level = At(plain.Update(0.0f, 0.0f), b.pivot);
        check(std::fabs(up.elevation - level.elevation - 0.3f) < 0.02f, "pitch is the mouse's too", up.elevation - level.elevation);
    }
    {
        Boom b;  // the collision pulls the camera in while it is turned
        b.pull = 0.4f;
        for (int i = 0; i < 40; ++i) {
            const View v = At(b.Update(1.0f, 0.0f), b.pivot);
            check(std::fabs(turned(v) - 1.0f) < 0.02f, "a pulled-in camera keeps the mouse's angle", turned(v));
        }
    }
    {
        const Boom b;
        Turn t{b.frame, b.pivot, b.target, b.target};
        const V3 same = WithoutTurn(t, {0.3f, 2.0f, 7.0f});
        check(orbit::Len(same) < 1e-4f, "no turn, nothing moved", orbit::Len(same));
        t.after = orbit::Add(b.pivot, orbit::RotY(orbit::Sub(b.target, b.pivot), 1.0f));
        check(orbit::Len(WithoutTurn(t, {500.0f, 0.0f, 0.0f})) == 0.0f, "a position that is not the turned camera's is left alone");
    }
    // With the speed carried into the mouse, a turn ends where it did with the turn fed back: a parked car, the mouse moving for a fifth
    // of a second and then still, at 60, 120 and 240 updates a second.
    for (const int fps : {60, 120, 240}) {
        for (const float degrees : {5.0f, 20.0f, 90.0f}) {
            Boom before, after;
            before.unturn = false;
            const float turn = degrees * 3.14159265f / 180.0f;
            const int moving = fps / 5;
            float at_stop_before = 0.0f, at_stop_after = 0.0f, end_before = 0.0f, end_after = 0.0f;
            for (int i = 1; i <= fps; ++i) {
                const float mouse = turn * float(std::min(i, moving)) / float(moving);
                end_before = turned(At(before.Update(mouse, 0.0f), before.pivot)) * 180.0f / 3.14159265f;
                end_after = turned(At(after.Update(mouse * TurnSpeed(0.75f), 0.0f), after.pivot)) * 180.0f / 3.14159265f;
                if (i == moving) at_stop_before = end_before, at_stop_after = end_after;
            }
            std::printf("%3d fps, mouse %2.0f degrees: before %6.2f when it stops, %6.2f settled; after %6.2f, %6.2f\n", fps, degrees,
                        at_stop_before, end_before, at_stop_after, end_after);
            check(std::fabs(end_after - at_stop_after) < 0.01f, "nothing moves after the mouse stops", end_after - at_stop_after);
            if (degrees <= 5.0f) check(std::fabs(end_after / end_before - 1.0f) < 0.01f, "a small turn ends where it did", end_after / end_before);
        }
    }
    check(TurnSpeed(0.75f) > 1.33f && TurnSpeed(0.75f) < 1.34f && TurnSpeed(1.0f) == 1.0f && TurnSpeed(0.0f) == 1.0f && TurnSpeed(0.1f) == 2.0f,
          "the speed carried into the mouse");
    if (!failed) std::printf("boom_unturn_test: passed\n");
    return failed ? 1 : 0;
}
