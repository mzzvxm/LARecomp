#pragma once

#include <cstdint>
#include <cstdlib>

#include "os/environment.h"
#include "replay_pace.h"
#include "settings/larecomp_settings.h"

namespace mc::pacing {

// The environment override bypasses the vendor limits, while the composed
// present ceiling applies to every result.
template <typename Generation, typename Dlss, typename Auto, typename Composed>
int32_t ResolveFrameLimit(int32_t player, bool overridden, Generation generation,
                          Dlss dlss, Auto automatic, Composed composed) {
    int32_t limit = player;
    if (!overridden) limit = automatic(player, dlss(generation(player)));
    return composed(limit);
}

// Each frame hook supplies its own platform policy through these entry points.
template <typename Generation, typename Dlss, typename Auto, typename Composed>
int32_t GuestFrameLimit(int32_t player, bool overridden, Generation generation,
                        Dlss dlss, Auto automatic, Composed composed) {
    return ResolveFrameLimit(player, overridden, generation, dlss, automatic, composed);
}

template <typename Generation, typename Dlss, typename Auto, typename Composed>
int32_t PresentFrameLimit(int32_t player, bool overridden, Generation generation,
                          Dlss dlss, Auto automatic, Composed composed) {
    return ResolveFrameLimit(player, overridden, generation, dlss, automatic, composed);
}

inline int32_t FpsLimitOverride() {
    static const int32_t limit = [] {
        if (const auto value = larecomp::os::ReadEnvironment("MCLA_FPS_CAP")) return std::atoi(value->c_str());
        return -1;
    }();
    return limit;
}

inline int32_t FpsLimit() {
    const int32_t override = FpsLimitOverride();
    return override >= 0 ? override : larecomp::settings::fps_limit.Get();
}

}  // namespace mc::pacing
