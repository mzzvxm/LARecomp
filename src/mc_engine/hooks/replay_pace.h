#pragma once

#include <atomic>
#include <cstdint>

namespace mc::pacing {

// A replay reads one recorded record per update, and the record holds that update's time step. The
// update therefore has to last as long as it did in the race, whatever the FPS limit is now: at another
// rate the flight before the race and the race itself would play in slow motion or fast forward.
//
// The step the replay gives this update, in seconds, or 0 when no replay is playing. The game hands the
// recorded step to its clock; a live update gets a negative one.
constexpr double ReplayStepFrom(bool playing, double clock_argument) {
    return playing && clock_argument > 0.0 && clock_argument < 1.0 ? clock_argument : 0.0;
}

// The shortest time this update lasts, in microseconds: the recorded step in a replay, else one frame
// of the limit; 0 is no limit.
constexpr double UpdatePeriodUs(double replay_step, int32_t limit) {
    if (replay_step > 0.0) return replay_step * 1000000.0;
    return limit > 0 ? 1000000.0 / limit : 0.0;
}

// The limit to hand a graphics vendor's own limiter: none while a replay is playing, because it would
// hold the replay to the player's rate.
constexpr int32_t VendorFrameLimit(double replay_step, int32_t limit) { return replay_step > 0.0 ? 0 : limit; }

// Set by the game clock at the start of each update (frame_pacing.cpp).
inline std::atomic<double> g_replay_step{0.0};
inline double ReplayStep() { return g_replay_step.load(std::memory_order_relaxed); }

}  // namespace mc::pacing
