// The camera boom's position filter without the game. At a steady frame rate the result must be the game's own formula to the bit, mouse
// turn included; with uneven frames the camera must hold still against the car. Build: the larecomp_camera_boom_filter_test target;
// exit 0 = passed.
#include "camera_boom_filter_core.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>

using larecomp::camboom::BoomMotion;
using larecomp::camboom::SteadyTarget;

namespace {

int g_checks = 0, g_failed = 0;
void Check(bool ok, const char* what, double value) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    std::printf("FAILED %s (%g)\n", what, value);
}

// A chase camera on flat ground behind a car driving along z: x is to the side of the car, z along it.
struct Camera {
    float x = 0.0f, z = -7.0f;  // against the car
};

struct Scene {
    float k = 0.75f;
    double turn = 0.0;  // the mouse's angle, added after the filter as the game build adds it
    bool steady_target = true;
    BoomMotion motion;
    Camera eye;
    float car[3] = {0.0f, 0.0f, 0.0f};
    bool fresh = false;

    void Update(double speed, double dt) {
        car[2] += static_cast<float>(speed * dt);
        float moved[3] = {};
        const bool judged = motion.Take(car, dt, fresh, moved);
        fresh = true;
        const float step = static_cast<float>(speed * dt);
        // The camera kept its place in the world while the car moved on.
        const float previous_x = eye.x, previous_z = eye.z - step;
        float target_x = 0.0f, target_z = -7.0f;
        if (steady_target && judged) {
            target_x = SteadyTarget(k, target_x, moved[0], dt, motion.average);
            target_z = SteadyTarget(k, target_z, moved[2], dt, motion.average);
        }
        const float x = previous_x + (target_x - previous_x) * k;
        const float z = previous_z + (target_z - previous_z) * k;
        const float c = static_cast<float>(std::cos(turn)), s = static_cast<float>(std::sin(turn));
        eye.x = x * c - z * s;
        eye.z = x * s + z * c;
    }
};

struct Run {
    double jump = 0.0;   // the largest move against the car in one update after 3 s, metres
    double place = 0.0;  // the mean place along the car after 3 s
};

Run Drive(float k, bool steady_target, double speed, const std::function<double(int)>& dt_of, double seconds) {
    Scene scene;
    scene.k = k;
    scene.steady_target = steady_target;
    Run r;
    double t = 0.0, sum = 0.0;
    int count = 0;
    for (int i = 0; t < seconds; ++i) {
        const double dt = dt_of(i);
        const float before = scene.eye.z;
        scene.Update(speed, dt);
        t += dt;
        if (t > 3.0) {
            r.jump = std::max(r.jump, double(std::fabs(scene.eye.z - before)));
            sum += scene.eye.z;
            ++count;
        }
    }
    r.place = sum / count;
    return r;
}

}  // namespace

int main() {
    // A steady frame rate: the game's own formula to the bit, at any speed, speeding up, and with the mouse holding an angle.
    for (const double fps : {30.0, 60.0, 120.0, 144.0, 165.0}) {
        for (const float k : {0.6f, 0.75f, 0.9f}) {
            for (const double degrees : {0.0, 20.0, 45.0, 90.0, 135.0}) {
                const double dt = double(float(1.0 / fps));
                Scene ours, game;
                ours.k = game.k = k;
                ours.turn = game.turn = degrees * 3.14159265358979 / 180.0;
                game.steady_target = false;
                double worst = 0.0;
                for (int i = 0; i < int(6 * fps); ++i) {
                    const double speed = std::min(60.0, 15.0 * i * dt);
                    ours.Update(speed, dt);
                    game.Update(speed, dt);
                    worst = std::max(worst, double(std::fabs(ours.eye.x - game.eye.x) + std::fabs(ours.eye.z - game.eye.z)));
                }
                Check(worst == 0.0, "steady rate: the game's camera", worst);
                // Parked, the turned camera comes to rest where the game's does.
                for (int i = 0; i < int(3 * fps); ++i) ours.Update(0.0, dt);
                const Camera rest = ours.eye;
                ours.Update(0.0, dt);
                const double moving = std::fabs(ours.eye.x - rest.x) + std::fabs(ours.eye.z - rest.z);
                Check(moving < 0.001, "steady rate: the turned camera settles", moving);
            }
        }
    }

    // Uneven frames: alternating 8 and 34 ms, and random from 8 to 45 ms.
    std::srand(5);
    for (const float k : {0.6f, 0.75f, 0.9f, 0.95f}) {
        for (const bool alternate : {true, false}) {
            const std::function<double(int)> dt_of = [alternate](int i) {
                return alternate ? (i % 2 ? 0.034 : 0.008) : 0.008 + 0.037 * (std::rand() / double(RAND_MAX));
            };
            const Run game = Drive(k, false, 45.0, dt_of, 8.0), ours = Drive(k, true, 45.0, dt_of, 8.0);
            std::printf("k %.2f %s: largest move per update %.4f m, the game's formula %.4f m\n", k,
                        alternate ? "alternating" : "random", ours.jump, game.jump);
            Check(ours.jump < 0.08 * game.jump, "uneven frames: the camera holds still", ours.jump / game.jump);
        }
    }

    // From 60 to 40 frames a second: the camera glides to its new place.
    {
        Scene scene;
        const double fast = 1.0 / 60.0, slow = 1.0 / 40.0, speed = 45.0;
        for (int i = 0; i < 300; ++i) scene.Update(speed, fast);
        const double from = scene.eye.z;
        double largest = 0.0;
        for (int i = 0; i < 200; ++i) {
            const float before = scene.eye.z;
            scene.Update(speed, slow);
            largest = std::max(largest, double(std::fabs(scene.eye.z - before)));
        }
        const double to = -7.0 - speed * slow * (1.0 - scene.k) / scene.k;
        Check(largest < 0.01, "a new frame rate: no jump", largest);
        Check(std::fabs(scene.eye.z - to) < 0.002, "a new frame rate: the game's place for it", scene.eye.z - to);
        Check(from - scene.eye.z > 0.1, "a new frame rate: the camera moved", from - scene.eye.z);
    }

    // A car put somewhere else, and a boom that is new or was left for a while: the game's own target.
    {
        BoomMotion m;
        float moved[3] = {};
        float car[3] = {0.0f, 0.0f, 0.0f};
        Check(!m.Take(car, 0.016, false, moved), "a new boom", m.average);
        car[2] = 0.7f;
        Check(m.Take(car, 0.016, true, moved) && m.average == 0.016, "the first movement starts the average", m.average);
        Check(SteadyTarget(0.75f, -7.0f, moved[2], 0.016, m.average) == -7.0f, "and leaves the target", moved[2]);
        car[2] = 500.0f;
        Check(!m.Take(car, 0.016, true, moved), "a teleport", moved[2]);
        car[2] = 500.7f;
        Check(m.Take(car, 0.016, true, moved) && std::fabs(moved[2] - 0.7f) < 0.001f, "driving on after it", moved[2]);
        Check(!m.Take(car, 0.016, false, moved) && m.average == 0.0, "a stale boom starts again", m.average);
        Check(m.Take(car, 0.2, true, moved) && m.average <= 1.0 / 30.0 + 1e-12, "a long first frame counts as a 30th", m.average);
    }

    // The average starts from the shorter of the first two updates.
    {
        for (const bool long_first : {true, false}) {
            BoomMotion m;
            float moved[3] = {};
            const float car[3] = {0.0f, 0.0f, 0.0f};
            m.Take(car, 0.008, false, moved);
            m.Take(car, long_first ? 0.033 : 1.0 / 120.0, true, moved);
            m.Take(car, long_first ? 1.0 / 120.0 : 0.033, true, moved);
            Check(m.average == 1.0 / 120.0, "a long frame among the first two does not set the average", m.average);
        }
        BoomMotion m;
        float moved[3] = {};
        const float car[3] = {0.0f, 0.0f, 0.0f};
        m.Take(car, 0.008, false, moved);
        m.Take(car, 0.001, true, moved);
        Check(m.average == 1.0 / 360.0, "one very short frame is held to a 360th", m.average);
    }
    // And the camera of a 120 fps drive with a long first frame is where a steady one is.
    {
        Scene hitch, steady;
        const double dt = double(float(1.0 / 120.0));
        hitch.Update(45.0, dt);
        steady.Update(45.0, dt);
        hitch.Update(45.0, 0.033);
        steady.Update(45.0, dt);
        for (int i = 0; i < 24; ++i) {
            hitch.Update(45.0, dt);
            steady.Update(45.0, dt);
        }
        Check(std::fabs(hitch.eye.z - steady.eye.z) < 0.01f, "no set back after a long first frame", hitch.eye.z - steady.eye.z);
    }

    // A share of 0 or 1 and a stopped clock are left alone.
    for (const float k : {0.0f, 1.0f}) Check(SteadyTarget(k, 2.0f, 1.0f, 0.01, 0.02) == 2.0f, "no filter stays", k);
    Check(SteadyTarget(0.5f, 2.0f, 1.0f, 0.0, 0.02) == 2.0f, "no time step", 0.0);

    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
