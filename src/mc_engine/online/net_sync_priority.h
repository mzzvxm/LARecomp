// When to send this car to a peer before the game's own timer is due. Pure logic, no SDK: the hook in
// net_sync_rate.cpp reads the car out of guest memory and asks Decide().
//
// The game sends a car on a distance-scaled timer (see net_sync_rate.cpp). Between two sends the other
// game moves its copy of the car in a straight line with the last velocity it was given, so the copy
// drifts away from the real car as soon as the driver brakes, turns or hits something, and the
// correction arrives up to a whole interval later (a second, far away). Decide() compares the real car with
// that straight-line copy and asks for a send as soon as the two differ by more than a limit, with a hard
// minimum time between two sends to the same peer.
//
// The record flags that travel with the input record (netcar+0x28, see net_sync_rate.cpp) are driver
// control bits, not collision or respawn bits, so a hit or a respawn shows up here as a velocity or position
// error instead. `event_mask` can still name flag bits that should force a send when they turn on.
#pragma once

#include <cmath>
#include <cstdint>

namespace larecomp::net_sync {

struct Vec3 {
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

// What the peer was last told: taken from the car when the state packet went out.
struct Sent {
    bool valid = false;
    float time = 0.0f;  // game seconds (flt_827D7514) of that send
    Vec3 pos;           // metres
    Vec3 vel;           // metres per second
    uint16_t flags = 0;
};

struct Now {
    float time = 0.0f;
    Vec3 pos;
    Vec3 vel;
    uint16_t flags = 0;
    float distance = 0.0f;  // metres to that peer's car (10000 when unknown)
};

struct Tuning {
    float min_interval_s = 0.05f;  // hard floor between two sends to one peer: at most 20 a second
    float pos_error_m = 0.25f;     // straight-line copy farther than this from the car: send
    float vel_error_mps = 3.0f;    // velocity changed by more than this since the last send: send
    float ref_distance_m = 100.0f; // the limits grow with distance / ref_distance_m ...
    float max_scale = 4.0f;        // ... up to this factor (a car 400 m away may be 1 m off)
    uint16_t event_mask = 0;       // flag bits that force a send when they turn on (0 = none)
};

enum class Reason : uint8_t { kNone, kPosition, kVelocity, kEvent };

inline float Dist(const Vec3& a, const Vec3& b) {
    const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// The game's own timer said "not yet". Should the car go out anyway?
inline Reason Decide(const Sent& sent, const Now& now, const Tuning& t) {
    if (!sent.valid) return Reason::kNone;  // never sent: the game's timer already says yes
    const float dt = now.time - sent.time;
    // A clock that went backwards (new race, new session) is not a reason to send.
    if (!(dt >= t.min_interval_s)) return Reason::kNone;

    if ((now.flags & t.event_mask & static_cast<uint16_t>(~sent.flags)) != 0) return Reason::kEvent;

    float scale = t.ref_distance_m > 0.0f ? now.distance / t.ref_distance_m : 1.0f;
    if (!(scale >= 1.0f)) scale = 1.0f;  // also catches NaN
    if (scale > t.max_scale) scale = t.max_scale;

    const Vec3 predicted{sent.pos.x + sent.vel.x * dt, sent.pos.y + sent.vel.y * dt,
                         sent.pos.z + sent.vel.z * dt};
    if (Dist(predicted, now.pos) > t.pos_error_m * scale) return Reason::kPosition;
    if (Dist(sent.vel, now.vel) > t.vel_error_mps * scale) return Reason::kVelocity;
    return Reason::kNone;
}

// Most sends a second one peer can get with this tuning, and what a sender with `peers` peers puts on the relay.
inline float MaxSendsPerSecondPerPeer(const Tuning& t) {
    return t.min_interval_s > 0.0f ? 1.0f / t.min_interval_s : 0.0f;
}

}  // namespace larecomp::net_sync
