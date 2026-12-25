// Small rules of the modloader that can be checked without the game.
// Standard library only, so that mod_rules_test.cpp builds on its own.
#pragma once

#include <algorithm>
#include <cstddef>
#include <string_view>
#include <utility>

namespace mc::modloader::rules {

// Whether a wheel's file name can stand in the wheel catalog. A wheel list is
// split on blanks and braces, and a name in it is at most 31 characters.
inline bool CatalogName(std::string_view name) {
    return !name.empty() && name.size() <= 31 &&
           std::all_of(name.begin(), name.end(), [](char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                      c == '_' || c == '-';
           });
}

// Writes `pieces` parts of one thing, all or none: `place` writes part `i` into a
// copy of `state`, which replaces `state` only when every part has gone in.
template <class State, class Place>
bool AllOrNothing(State& state, size_t pieces, Place place) {
    State trial = state;
    for (size_t i = 0; i < pieces; ++i)
        if (!place(trial, i)) return false;
    state = std::move(trial);
    return true;
}

}  // namespace mc::modloader::rules
