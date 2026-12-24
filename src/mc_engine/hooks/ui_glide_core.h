#pragma once
// The blend between a UI movie's 30 a second steps (ui_smooth.cpp) and the steps' schedule (ui.cpp), with no game or host
// dependency: ui_glide_core_test.cpp.
//
// A step's value is glided to from the value before it, over one step period, starting at the step's place on the schedule. So what is
// drawn follows the steps one period behind, at any frame rate. The glide must not restart from what the last frame showed: that frame
// was drawn before the step's time, so the first frame of the new glide would show it again, every second frame at 60 FPS.
#include <cmath>
#include <cstdint>

namespace larecomp::uiglide {

// Blending is worth its delay while the frames are shorter than a step, so that some steps would otherwise stay up longer than others.
// Two lines, so that a frame cap near one of them does not switch it on and off: on at 87% of a step or less (29 ms, 34.5 FPS),
// off above 90% (30 ms, 33.3 FPS).
inline bool Worth(bool on, uint32_t frame_us, uint32_t period_us) {
    if (!frame_us || !period_us) return false;
    const uint64_t frame = uint64_t(frame_us) * 100;
    return on ? frame <= uint64_t(period_us) * 90 : frame <= uint64_t(period_us) * 87;
}

// Whether a paced movie steps in an update at `now`. A step may come up to a quarter period early, and `step_at` is then its place on
// the schedule, which is after `now`. `next_due` is 0 before the first step.
inline bool Due(int64_t& next_due, int64_t now, int64_t period, int64_t& step_at) {
    step_at = now;
    if (next_due && now + period / 4 < next_due) return false;
    const bool behind = !next_due || now > next_due + period;
    step_at = behind ? now : next_due;
    next_due = behind ? now + period : next_due + period;
    return true;
}

inline double Alpha(uint64_t now, uint64_t t0, uint64_t period) {
    if (now <= t0) return 0.0;
    return now - t0 >= period ? 1.0 : double(now - t0) / double(period);
}

inline float Lerp(float a, float b, double alpha) { return alpha >= 1.0 ? b : float(double(a) + (double(b) - a) * alpha); }
inline int8_t Lerp(int8_t a, int8_t b, double alpha) {
    return alpha >= 1.0 ? b : int8_t(std::lround(double(a) + (double(b) - a) * alpha));
}

// N numbers that change in steps.
template <typename T, int N>
struct Glide {
    T from[N]{}, to[N]{};
    T was_from[N]{}, was_to[N]{};  // the glide before, shown until the newest step's time comes
    uint64_t t0 = 0, was_t0 = 0;

    // The value is shown as it is from `at` on: a new object, a cut.
    void Reset(const T* v, uint64_t at, int n = N) {
        for (int k = 0; k < n; ++k) from[k] = to[k] = was_from[k] = was_to[k] = v[k];
        t0 = was_t0 = at;
    }
    // A step whose place on the schedule is `at` set the value to `v`.
    void Step(const T* v, uint64_t at, uint64_t period, int n = N) {
        if (at == t0) {  // changed again within one step: only where it goes
            for (int k = 0; k < n; ++k) to[k] = v[k];
            return;
        }
        T start[N]{};
        Eval(at, period, start, n);
        for (int k = 0; k < n; ++k) was_from[k] = from[k], was_to[k] = to[k], from[k] = start[k], to[k] = v[k];
        was_t0 = t0;
        t0 = at;
    }
    void Eval(uint64_t now, uint64_t period, T* out, int n = N) const {
        const bool early = now < t0;
        const T* a = early ? was_from : from;
        const T* b = early ? was_to : to;
        const double alpha = Alpha(now, early ? was_t0 : t0, period);
        for (int k = 0; k < n; ++k) out[k] = Lerp(a[k], b[k], alpha);
    }
};

}  // namespace larecomp::uiglide
