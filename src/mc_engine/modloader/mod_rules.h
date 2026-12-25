// Small rules of the modloader that can be checked without the game.
// Standard library only, so that mod_rules_test.cpp builds on its own.
#pragma once

#include <cstddef>
#include <utility>

namespace mc::modloader::rules {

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
