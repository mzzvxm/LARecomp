#pragma once
//
// A window's own key closing it. While a window has the keyboard the UI system
// never runs the hotkey that opened it, so the window watches the key itself.
// It closes on the release: closing on the press would hand a held key's repeats
// to the hotkey, which would open the window again.
//

namespace larecomp::ui {

class CloseKeyLatch {
public:
    // Once a drawn frame: the frame number, whether the key is down, whether the
    // held modifiers are the binding's, and whether a text field has the
    // keyboard. True when the window should close.
    bool Update(int frame, bool down, bool modifiers_match, bool typing) {
        // Not drawn last frame: the window has just opened, and the press that
        // opened it may still be down.
        if (frame != frame_ && frame != frame_ + 1) state_ = State::kWaitUp;
        frame_ = frame;
        if (typing) {
            state_ = State::kWaitUp;
        } else if (state_ == State::kWaitUp) {
            if (!down) state_ = State::kReady;
        } else if (state_ == State::kReady) {
            if (down) state_ = modifiers_match ? State::kPressed : State::kWaitUp;
        } else if (!down) {
            state_ = State::kReady;
            return true;
        }
        return false;
    }

private:
    enum class State { kWaitUp, kReady, kPressed };
    State state_ = State::kWaitUp;
    int frame_ = -2;
};

}  // namespace larecomp::ui
