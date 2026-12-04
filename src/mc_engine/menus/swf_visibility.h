#pragma once

#include <cctype>
#include <optional>
#include <string_view>

#include "swf_layout.h"

namespace larecomp::swf {
namespace visibility_detail {

inline bool Plausible(uint32_t address) { return address >= 0x10000u && address < 0xC0000000u; }

inline uint32_t Word(const uint8_t* base, uint32_t address) {
    return (uint32_t(base[address]) << 24) | (uint32_t(base[address + 1]) << 16) |
           (uint32_t(base[address + 2]) << 8) | base[address + 3];
}

inline bool NameIs(const uint8_t* base, uint32_t address, std::string_view name) {
    if (!Plausible(address)) return false;
    for (char c : name) {
        if (std::tolower(base[address++]) != c) return false;
    }
    return base[address] == 0;
}

inline std::optional<bool> TreeDraws(const uint8_t* base, uint32_t instance, std::string_view name,
                                     unsigned depth, unsigned& visits) {
    using namespace layout;
    if (visits == 0 || depth == 0 || !Plausible(instance)) return std::nullopt;
    --visits;
    if (!base[instance + kInstDrawn] || !base[instance + kInstAlpha]) return false;
    if (NameIs(base, Word(base, instance + kInstName), name)) return true;
    for (uint32_t child = Word(base, instance + kInstFirstChild); child;
         child = Word(base, child + kInstNext)) {
        const auto drawn = TreeDraws(base, child, name, depth - 1, visits);
        if (drawn != false) return drawn;
    }
    return false;
}

}  // namespace visibility_detail

struct InstanceVisibility {
    std::optional<bool> drawn;
    unsigned visits_left = 4096;
};

// Read the display trees of enabled movies on the game thread. An incomplete
// traversal cannot establish that the named instance is absent.
inline InstanceVisibility DrawsInstance(const uint8_t* base, uint32_t manager, std::string_view name) {
    using namespace layout;
    using namespace visibility_detail;
    InstanceVisibility result;
    if (!base || !Plausible(manager)) return result;
    const uint32_t buckets = Word(base, manager + kMgrMovieMap);
    const unsigned count = (unsigned(base[manager + kMgrMovieCount]) << 8) | base[manager + kMgrMovieCount + 1];
    if (!Plausible(buckets) || !count) return result;

    bool visited = false;
    for (unsigned i = 0; i < count; ++i) {
        if (result.visits_left == 0) return result;
        --result.visits_left;
        for (uint32_t node = Word(base, buckets + 4 * i); node; node = Word(base, node + kMovieNodeNext)) {
            if (result.visits_left == 0 || !Plausible(node)) return result;
            --result.visits_left;
            if (!base[node + kMovieNodeKeyLength] && !base[node + kMovieNodeKeyLength + 1]) continue;
            const uint32_t holder = Word(base, node + kMovieNodeHolder);
            const uint32_t movie = Plausible(holder) ? Word(base, holder) : 0;
            if (!Plausible(movie) || !base[movie + kMovieEnabled]) continue;
            const uint32_t context = Word(base, movie + kMovieContext);
            if (!Plausible(context)) continue;
            const uint32_t root = Word(base, context + kCtxRoot);
            if (!Plausible(root)) continue;
            visited = true;
            const auto drawn = TreeDraws(base, root, name, 32, result.visits_left);
            if (drawn != false) return {drawn, result.visits_left};
        }
    }
    if (visited) result.drawn = false;
    return result;
}

}  // namespace larecomp::swf
