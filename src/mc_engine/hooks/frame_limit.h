#pragma once

#include <cstdint>
#include <cstdlib>

#include "os/environment.h"
#include "settings/larecomp_settings.h"

namespace mc::pacing {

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
