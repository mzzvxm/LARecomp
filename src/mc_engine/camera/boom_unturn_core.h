#pragma once
// Keeps the mouse's turn out of the camera boom's position filter. No game or host dependency: boom_unturn_test.cpp.
//
// Each update the boom moves the camera from where it was towards where it wants it, by a share k. "Where it was" is the finished
// position, with the mouse's turn in it, so the next update moved towards the unturned target from a turned place and the turn was then
// added again: the view went about 1/k as far as the mouse and reached it over a few updates. The filter is now given the place the
// camera would have been without the turn.
#include <algorithm>
#include <cmath>

#include "mc_engine/camera/camera_orbit_core.h"

namespace larecomp::camboom {

using camorbit::V3;

// The car's frame in the world: its axes and where it is.
struct Frame {
    V3 right{1, 0, 0}, up{0, 1, 0}, back{0, 0, 1}, pos{};
};
inline V3 ToCar(const Frame& f, const V3& world) { return {camorbit::Dot(world, f.right), camorbit::Dot(world, f.up), camorbit::Dot(world, f.back)}; }
inline V3 ToWorld(const Frame& f, const V3& car) {
    return camorbit::Add(camorbit::Add(camorbit::Scale(f.right, car.x), camorbit::Scale(f.up, car.y)), camorbit::Scale(f.back, car.z));
}

// What the mouse did to the camera in one update, in that update's car axes.
struct Turn {
    Frame frame;
    V3 pivot;   // what it turned about
    V3 before;  // the camera as the boom built it
    V3 after;   // the camera as it was turned
};

// How far to move the finished position `previous` (world) to have it without the turn. The turn is undone as angles about the pivot, so
// a camera the collision then pulled in keeps its distance and loses only the angle. Zero when there is nothing to go by: no turn, or a
// position that is not the turned camera's any more (a cut, a respawn).
inline V3 WithoutTurn(const Turn& t, const V3& previous) {
    const V3 pivot = camorbit::Add(t.frame.pos, ToWorld(t.frame, t.pivot));
    const V3 seen = ToCar(t.frame, camorbit::Sub(previous, pivot));
    const V3 before = camorbit::Sub(t.before, t.pivot), after = camorbit::Sub(t.after, t.pivot);
    const float r = camorbit::Len(seen), rb = camorbit::Len(before), ra = camorbit::Len(after);
    if (!(r > 0.01f && rb > 0.01f && ra > 0.01f) || !(camorbit::Len(camorbit::Sub(seen, after)) <= ra + 1.0f)) return {};
    const float azimuth = std::atan2(seen.x, seen.z) + std::atan2(before.x, before.z) - std::atan2(after.x, after.z);
    constexpr float kHalfPi = 1.5707963f;
    const float elevation = std::clamp(std::atan2(seen.y, camorbit::HorizLen(seen)) + std::atan2(before.y, camorbit::HorizLen(before)) -
                                           std::atan2(after.y, camorbit::HorizLen(after)),
                                       -kHalfPi, kHalfPi);
    const float radius = r * rb / ra, flat = radius * std::cos(elevation);
    const V3 unturned{flat * std::sin(azimuth), radius * std::sin(elevation), flat * std::cos(azimuth)};
    return ToWorld(t.frame, camorbit::Sub(unturned, seen));
}

// The same feedback made the mouse faster, by 1/k near the start of a turn, and players have their sensitivity set for that: the mouse's
// counts are multiplied by it instead. `k` is the filter's share on the axis the turn moves the camera along.
inline float TurnSpeed(float k) { return k > 0.0f && k < 1.0f ? std::min(1.0f / k, 2.0f) : 1.0f; }

}  // namespace larecomp::camboom
