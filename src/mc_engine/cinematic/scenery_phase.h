#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>

namespace mc::cinematic::scenery {

inline constexpr double kGameTime = -1.0;

struct CloudPhase {
    float offset = 0.0f;
    int32_t wraps = 0;
};

// The sky starts at offset 10 and its evaluator takes both the wrapped offset
// and a signed 32-bit wrap count.
inline CloudPhase CloudsAt(double t, float rate) {
    constexpr float kStart = 10.0f;
    constexpr double kPeriod = 24.0;
    constexpr double kSpan = kPeriod * 2147483648.0;
    if (t < 0.0 || !std::isfinite(t) || !(rate > 0.0f) || !std::isfinite(rate)) return {kStart, 0};
    const double phase = std::fmod(std::fmod(t, kSpan / rate) * rate + kStart, kSpan);
    return {static_cast<float>(std::fmod(phase, kPeriod)), static_cast<int32_t>(std::floor(phase / kPeriod))};
}

struct SignalPhase {
    uint32_t approach = 0;
    float elapsed = 0.0f;
};

// Use the controller's configured intervals and visit the approaches in their stored order.
inline SignalPhase SignalsAt(double t, uint32_t approaches, double interval) {
    if (t < 0.0 || approaches == 0 || !(interval > 0.0) || !std::isfinite(t) || !std::isfinite(interval)) return {};
    const double cycle = std::fmod(t, interval * approaches);
    const auto approach = static_cast<uint32_t>(cycle / interval);
    return {approach, static_cast<float>(cycle - approach * interval)};
}

// The update and the picture rendered from it can overlap the next update.
inline std::atomic<double> update_time{kGameTime};
inline std::atomic<double> render_time{kGameTime};

inline void SetUpdateTime(double t) { update_time.store(t, std::memory_order_release); }
inline double UpdateTime() { return update_time.load(std::memory_order_acquire); }
inline void OnHandOver() { render_time.store(UpdateTime(), std::memory_order_release); }
inline double RenderTime() { return render_time.load(std::memory_order_acquire); }

}  // namespace mc::cinematic::scenery
