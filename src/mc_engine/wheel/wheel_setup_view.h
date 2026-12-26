#pragma once
//
// Between the setup window (mc_engine/ui/wheel_setup.cpp, UI thread) and the wheel thread, which owns the
// devices and runs the steps (wheel_setup_core.h). Every function here may be called from any thread.
//

#include "wheel_setup_core.h"

#include <cstdint>
#include <string>
#include <vector>

namespace larecomp::wheel {

enum class SetupCommand { kNext, kSkip, kBack, kCancel, kEverything, kCentre, kPedals, kButtons, kTest, kRotation, kDrawn };

struct SetupBar {
    std::string label;
    float value = 0.0f;    // 0..1, or -1..1 when centred
    bool centred = false;  // steering, and anything not known to be a pedal
};

struct SetupView {
    setup::Step step = setup::Step::kClosed;
    std::string text, note, hint;
    int cursor = 0;  // the start page's row a wheel button chooses
    setup::Choices can;
    int rotation = 0;       // the angle picked, 0 = keep the default
    int default_rotation = 900;
    std::string wheel;      // name of the wheel being set up, once known
    std::vector<SetupBar> bars;
    std::string pressed;    // buttons held down now, in words
    // The test page: what the game would read.
    bool test_ready = false;
    float steer = 0.0f, throttle = 0.0f, brake = 0.0f;
    std::string test_buttons;
    std::string ffb;  // one line about force feedback
    std::string shifter;  // that the shifter needs Manual transmission, or empty
};

// Asks for the window. ask: start on "A wheel was found. Set it up now?".
void OpenSetup(bool ask = false);
// True from the request until the setup is over.
bool SetupIsOpen();
void SendSetup(SetupCommand command, int value = 0);
SetupView ReadSetup();

}  // namespace larecomp::wheel
