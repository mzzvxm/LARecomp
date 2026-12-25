#pragma once
//
// How long a UI transition's part lasts, in seconds (hooks/ui_transitions.cpp, sub_82229060). Pure:
// transition_time_test.cpp compiles it alone.
//
// The game rounds every duration and delay it sets to whole updates of the length the update it is
// setting them in happens to have. On the console that is always 1/30 s. At a frame rate that moves,
// the same camera flight gets another length each time it is set up, so a replay's flight to the
// start ends in another update than the race's did, the countdown starts there, and the replay ends
// at the first car that is not where it was.
//
#include <cmath>

namespace mc::ui {

constexpr float kConsoleStep = 1.0f / 30.0f;

// `seconds` rounded to whole console updates, in the game's own arithmetic: its updates a second are
// 1 / step in single precision, 29.999998 here, so 3.75 s rounds down to 112 updates.
inline float WholeConsoleUpdates(float seconds) {
    const float fps = 1.0f / kConsoleStep;
    const float updates = seconds * fps;
    return std::trunc(updates + std::copysign(0.5f, updates)) / fps;
}

}  // namespace mc::ui
