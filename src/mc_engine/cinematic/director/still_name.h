#pragma once

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <string>

namespace mc::cinematic::director {

inline long long ScheduledStillMilliseconds(double time) {
    return std::llround(time * 1000.0);
}

inline std::string ScheduledStillName(double time, size_t index) {
    char name[96];
    std::snprintf(name, sizeof(name), "t%06lld-%04zu.png", ScheduledStillMilliseconds(time), index);
    return name;
}

}  // namespace mc::cinematic::director
