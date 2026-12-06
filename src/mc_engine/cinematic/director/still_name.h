#pragma once

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <string>

namespace mc::cinematic::director {

inline std::string ScheduledStillName(double time, size_t index) {
    char name[96];
    std::snprintf(name, sizeof(name), "t%06lld-%04zu.png", static_cast<long long>(std::llround(time * 1000.0)), index);
    return name;
}

}  // namespace mc::cinematic::director
