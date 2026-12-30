#pragma once

#include <cstdint>

namespace mc::title_logo {

// The startup movie (legals.swf, or sc_legals.swf) sets savegame_anim once its legal pages and studio
// logos are over and the game's logo stands: after 661 steps of legals.swf. The cap ends the start of
// a movie that never sets it.
inline constexpr uint32_t kMaxSteps = 900;

struct Steps {
    uint32_t steps = 0;
    bool reached = false;
};

// `savegame_anim()` reads the movie's variable, `step()` advances the movie by one frame.
template <class Read, class Step>
Steps StepToLogo(Read&& savegame_anim, Step&& step) {
    Steps result;
    while (!(result.reached = savegame_anim() != 0) && result.steps < kMaxSteps) {
        step();
        ++result.steps;
    }
    return result;
}

}  // namespace mc::title_logo
