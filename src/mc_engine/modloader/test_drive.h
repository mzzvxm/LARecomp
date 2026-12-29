#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>

#include "rsc5_placement.h"

namespace mc::modloader {

// A lower bound only. Parts depend on the configuration, and a car can
// use either texture pack. Never reject a car on the current free count.
template <class Lookup>
const char* TestDriveProblem(std::string_view name, uint64_t capacity, Lookup lookup) {
    if (name.empty() || name == "?") return nullptr;
    const std::string car(name);
    const std::string dir = "resources/vehicle/" + car + "/";
    const auto bytes = [&](const std::string& file) -> uint64_t {
        const auto flag = lookup(dir + file);
        if (!flag) return UINT64_MAX;
        return SegmentBytes(*flag, *flag >> 11) + SegmentBytes(*flag >> 15, *flag >> 26);
    };
    const auto tune = bytes(car + ".xct");
    if (tune == UINT64_MAX) return "missing handling file (.xct)";
    const auto body = std::min({bytes("body_lod_0.xrsc"), bytes("body_lod_1.xrsc"), bytes("body_lod_2.xrsc")});
    if (body == UINT64_MAX) return "no body models";
    const auto textures = std::min(bytes(car + ".xtp"), bytes(car + ".xtl"));
    if (textures == UINT64_MAX) return "no texture pack (.xtp or .xtl)";
    if (capacity && body + textures > capacity) return "body and textures exceed the streaming heaps";
    return nullptr;
}

// Stock configurations may be served outside the base model directory.
// A missing path in that archive cannot disprove a stock entry.
template <class Shipped, class Lookup>
const char* CheckShowroomModel(std::string_view name, uint64_t capacity, Shipped shipped, Lookup lookup) {
    if (name.empty() || name.size() >= 32 || name == "?") return nullptr;
    if (shipped("resources/vehicle/configs/" + std::string(name) + ".xcc")) return nullptr;
    return TestDriveProblem(name, capacity, lookup);
}

}  // namespace mc::modloader
