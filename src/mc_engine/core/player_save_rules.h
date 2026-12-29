#pragma once
//
// A save the player asked for (the pause menu's SAVE GAME), followed until the
// game has finished it. No game and no SDK needed.
//
// The game starts no save while Autosave is off, and its save manager does not
// move at all while it is off. So the flag is cleared when the player asks and
// set again only once the manager is idle, which is some time after the save is
// written: it reads the list of saves again first.

#include <cstdint>
#include <string>

namespace mc::player_save {

// The pause menu's save row sends this just before CAREER_AUTOSAVE, the event
// the game's own autosaves send too: it is how a press is told from them.
inline constexpr const char* kPauseSaveEvent = "RX_PAUSE_SAVE";

// Makes the save row of tune/ui/pausemenu.sc.xml send both. False, with the
// text untouched, when the row is not the game's own (a mod's, or amended).
inline bool AmendPauseMenu(std::string& text, std::string* missing = nullptr) {
    const auto miss = [&](const char* why) {
        if (missing) *missing = why;
        return false;
    };
    const size_t row = text.find("id=\"PM_Save\"");
    if (row == std::string::npos) return miss("the SAVE GAME row (no PM_Save)");
    const size_t row_end = text.find("</state>", row);
    const size_t start = text.find("<transition", row);
    if (row_end == std::string::npos || start == std::string::npos || start > row_end)
        return miss("the SAVE GAME row transition");
    constexpr const char* kEnd = "</transition>";
    const size_t end = text.find(kEnd, start);
    if (end == std::string::npos || end > row_end) return miss("the SAVE GAME row transition");
    const std::string old = text.substr(start, end - start);
    const std::string send = "target=\"game.sendMcEvent('CAREER_AUTOSAVE')\"";
    if (old.find(send) == std::string::npos || old.find("<action") != std::string::npos)
        return miss("the SAVE GAME row (missing or already changed)");
    const std::string repl = std::string("<transition event=\"uinput.action_pressed\">") +
        "<action expr=\"game.sendMcEvent('" + kPauseSaveEvent + "')\"></action>" +
        "<action expr=\"game.sendMcEvent('CAREER_AUTOSAVE')\"></action>";
    text.replace(start, end - start, repl);
    return true;
}

// What the game's save manager shows on one frame.
struct SaveState {
    uint32_t manager = 0;   // its address: 0, there is none
    bool disabled = false;  // the game's "disablesave"
    bool off = false;       // Autosave is off, or the player went on without saving
    bool busy = false;      // a save, or what follows it, is under way
    uint32_t written = 0;   // saves written since the game started
    bool older = false;     // a career file is there, and none was loaded or saved in this run
};

enum class Step {
    kNone,       // nothing asked
    kWait,       // not finished yet
    kSaveAgain,  // what was in the way is over: start ours
    kSaved,      // written
    kClose,      // written, and the game was to close
    kRefused,    // the game is not saving now
    kFailed,     // the save was not written
    kAsk,        // an older save would be replaced: asked for again, it is
};

inline constexpr float kStartSeconds = 5.0f;    // a save that never begins
inline constexpr float kStoppedSeconds = 2.0f;  // one that ended without being written
inline constexpr float kMostSeconds = 30.0f;

// Request comes first, then the game gets the save event (Handled), and Tick and
// PutBack run every frame.
class PlayerSave {
public:
    // `close`: the game closes once it is written. `ready` false: what was to be
    // saved could not be prepared. Ask TakeThrough right after.
    Step Request(bool close, bool ready, const SaveState& s) {
        Forget(s);
        // A save over one that was never loaded takes a second press; the row's
        // own autosave event must then save nothing.
        if (s.older && !s.disabled && s.manager && !pending_ && (!asked_ || !ready)) {
            swallow_ = true;
            swallowed_for_ = 0.0f;
            if (!asked_) {
                asked_ = true;
                manager_ = s.manager;
                close_ = close;
                return Step::kAsk;
            }
        }
        if (!ready || s.disabled || !s.manager) {
            pending_ = false;
            close_ = close;
            return ready ? Step::kRefused : Step::kFailed;
        }
        manager_ = s.manager;
        // A second press while the save is not written yet waits for that save.
        if (pending_ && !wrote_) {
            close_ = close_ || close;
            return Step::kWait;
        }
        close_ = close || (pending_ && close_);
        pending_ = true;
        // Something already under way may not hold what was just changed.
        in_the_way_ = s.busy;
        Watch(s);
        return Step::kWait;
    }

    // True: the caller clears the Autosave-off flag now; it is owed back.
    bool TakeThrough(const SaveState& s) {
        if (!pending_ || !s.off) return false;
        held_ = true;
        return true;
    }

    // True: the caller sets the flag again now.
    bool PutBack(const SaveState& s) {
        Forget(s);
        if (!held_ || pending_ || s.busy) return false;
        held_ = false;
        return !s.off;
    }

    // The player, or one of the game's dialogs, has just set Autosave: that
    // choice stands, and nothing is owed back.
    void Chosen() { held_ = false; }

    // True once: the autosave event that follows a press that was asked back.
    bool Swallow() {
        const bool was = swallow_;
        swallow_ = false;
        return was;
    }
    // The menu the question was asked in has been left.
    void Left() { asked_ = false; }
    bool asked() const { return asked_; }

    bool pending() const { return pending_; }
    bool closing() const { return close_; }
    bool holding() const { return held_; }

    // The game has had the event. `allowed`: its own test for saving the career
    // at all. `started`: something is under way or was written since.
    void Handled(bool allowed, bool started) {
        if (pending_ && !wrote_ && (!allowed || (!in_the_way_ && !started))) refused_ = true;
    }

    Step Tick(const SaveState& s, float dt) {
        Forget(s);
        // It comes at once or not at all.
        swallowed_for_ += dt;
        if (swallowed_for_ > 1.0f) swallow_ = false;
        if (!pending_) return Step::kNone;
        if (refused_) return End(Step::kRefused);
        waited_ += dt;
        if (in_the_way_) {
            if (!s.busy) {
                in_the_way_ = false;
                Watch(s);
                return Step::kSaveAgain;
            }
            return waited_ >= kMostSeconds ? End(Step::kFailed) : Step::kWait;
        }
        began_ = began_ || s.busy;
        wrote_ = wrote_ || s.written != written_;
        if (wrote_) {
            if (s.busy && waited_ < kMostSeconds) return Step::kWait;
            return End(close_ ? Step::kClose : Step::kSaved);
        }
        stopped_ = began_ && !s.busy ? stopped_ + dt : 0.0f;
        if (s.off || (!began_ && waited_ >= kStartSeconds) || stopped_ >= kStoppedSeconds || waited_ >= kMostSeconds) {
            return End(Step::kFailed);
        }
        return Step::kWait;
    }

private:
    // Another save manager (or none) knows nothing of what was asked of the old one.
    void Forget(const SaveState& s) {
        if (manager_ && s.manager != manager_) {
            manager_ = 0;
            pending_ = held_ = asked_ = swallow_ = false;
        }
    }
    void Watch(const SaveState& s) {
        refused_ = began_ = wrote_ = false;
        written_ = s.written;
        waited_ = stopped_ = 0.0f;
    }
    Step End(Step step) {
        pending_ = false;
        return step;
    }

    uint32_t manager_ = 0;
    bool pending_ = false;
    bool close_ = false;
    bool held_ = false;
    bool asked_ = false;
    bool swallow_ = false;
    float swallowed_for_ = 0.0f;
    bool in_the_way_ = false;
    bool refused_ = false;
    bool began_ = false;
    bool wrote_ = false;
    uint32_t written_ = 0;
    float waited_ = 0.0f;
    float stopped_ = 0.0f;
};

}  // namespace mc::player_save
