// A save the player asked for (player_save_rules.h): no game, no SDK. The
// manager here behaves as the game's: it does nothing while Autosave is off, and
// stays busy for a while after a save is written.

#include "player_save_rules.h"

#include <cstdio>
#include <string>

namespace {

using mc::player_save::PlayerSave;
using mc::player_save::SaveState;
using mc::player_save::Step;

int g_failures = 0;
int g_checks = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL: %s\n", what);
    }
}

struct Manager {
    uint32_t address = 1;
    bool off = false;
    bool disabled = false;
    int writing = 0;  // frames until written
    int listing = 0;  // frames busy after that
    uint32_t written = 0;
    bool fail = false;  // the save ends without being written
    int saves = 0;

    SaveState State() const { return {address, disabled, off, writing > 0 || listing > 0, written}; }
    // The game's start: nothing while off or busy.
    bool Start() {
        if (off || writing > 0 || listing > 0) return false;
        writing = 3;
        ++saves;
        return true;
    }
    void Update() {
        if (off) return;
        if (writing > 0) {
            if (--writing == 0 && !fail) {
                ++written;
                listing = 10;
            }
        } else if (listing > 0) {
            --listing;
        }
    }
};

struct Game {
    Manager m;
    PlayerSave save;
    Step last = Step::kNone;
    Step ended = Step::kNone;  // the last step that ended a request
    bool refuses = false;      // the career's handler saves nothing (online)
    bool older = false;        // a save is there that was never loaded

    void Note(Step step) {
        if (step == Step::kNone) return;
        last = step;
        if (step != Step::kWait && step != Step::kSaveAgain) ended = step;
    }
    void Flag() {
        if (save.PutBack(m.State())) m.off = true;
    }
    void Through() {
        if (save.TakeThrough(m.State())) m.off = false;
    }
    // A row pressed: the request, then the game's event.
    void Press(bool close, bool ready = true, bool allowed = true) {
        ended = Step::kNone;
        SaveState state = m.State();
        state.older = older;
        const Step step = save.Request(close, ready, state);
        Note(step);
        if (step != Step::kAsk) Through();
        Event(allowed);
    }
    // CAREER_AUTOSAVE, as the hook on the career's handler sees it.
    void Event(bool allowed = true) {
        if (save.Swallow()) return;
        const uint32_t before = m.written;
        if (allowed && !refuses && m.Start()) older = false;
        const SaveState s = m.State();
        save.Handled(allowed, s.busy || s.written != before);
    }
    void Frames(int n) {
        for (int i = 0; i < n; ++i) {
            m.Update();
            const Step step = save.Tick(m.State(), 0.1f);
            Note(step);
            if (step == Step::kSaveAgain) {
                Through();
                Event();
            }
            Flag();
        }
    }
};

}  // namespace

int main() {
    {
        Game g;
        g.m.off = true;
        g.Press(false);
        Check(!g.m.off, "Autosave off is lifted for the press");
        g.Frames(3);
        Check(g.m.written == 1 && !g.m.off, "written, and still lifted while the manager is busy");
        g.Frames(20);
        Check(g.ended == Step::kSaved && g.m.off, "saved, then off again");
        g.Press(false);
        g.Frames(30);
        Check(g.ended == Step::kSaved && g.m.written == 2 && g.m.off, "the same a second time");
    }
    {
        Game g;
        g.m.off = true;
        g.Press(false);
        g.Frames(5);  // written, the list still being read
        g.Press(false);
        g.Frames(60);
        Check(g.m.written == 2 && g.m.saves == 2 && g.m.off, "a press right after the write saves again");
        Check(g.ended == Step::kSaved, "and says nothing went wrong");
    }
    {
        Game g;
        g.Press(false);
        g.Frames(1);
        g.Press(false);
        g.Frames(30);
        Check(g.ended == Step::kSaved && g.m.saves == 1, "a second press before the write waits for it");
    }
    {
        Game g;
        g.Press(false);
        g.Frames(1);
        g.Press(true);
        g.Frames(30);
        Check(g.ended == Step::kClose && g.m.saves == 1, "quit during a save closes after it");
    }
    {
        Game g;
        g.Press(true);
        g.Frames(5);
        Check(g.ended == Step::kNone, "not closed while the manager is busy");
        g.Frames(30);
        Check(g.ended == Step::kClose, "closed once idle");
    }
    {
        Game g;
        g.m.writing = 4;  // a save nobody asked for
        g.Press(true);
        g.Frames(60);
        Check(g.ended == Step::kClose && g.m.written == 2, "another save first, then ours, then close");
    }
    {
        Game g;
        g.m.off = true;
        g.m.fail = true;
        g.Press(true);
        g.Frames(60);
        Check(g.ended == Step::kFailed && g.m.off && !g.save.holding(), "a failed save: told, and off again");
    }
    {
        Game g;
        g.m.off = true;
        g.Press(true);
        g.m.writing = 100000;  // a dialog left open
        g.Frames(400);
        Check(g.ended == Step::kFailed, "the time limit: told");
        Check(!g.m.off && g.save.holding(), "off stays lifted while the manager is busy");
        g.m.writing = 1;
        g.Frames(30);
        Check(g.m.off && !g.save.holding(), "and comes back once it is idle");
    }
    {
        Game g;
        g.Press(true);
        g.Frames(2);
        g.m.listing = 100000;
        g.Frames(400);
        Check(g.ended == Step::kClose, "written but never idle still closes");
    }
    {
        // To the title in between: the manager goes back to idle, or is another one.
        Game g;
        g.m.off = true;
        g.Press(false);
        g.m.writing = 0;
        g.Frames(60);
        Check(g.ended == Step::kFailed && g.m.off, "cut off: told, and off again");
        g.m.off = true;
        g.Press(false);
        g.m = Manager{};
        g.m.address = 2;
        g.Frames(60);
        Check(!g.m.off && !g.save.pending() && !g.save.holding(), "a new manager is left alone");
    }
    {
        Game g;
        g.m.off = true;
        g.Press(false, true, false);
        g.Frames(1);
        Check(g.ended == Step::kRefused && g.m.off, "the game declines: told at once, off again");
    }
    {
        Game g;
        g.m.disabled = true;
        g.Press(true);
        Check(g.ended == Step::kRefused && g.save.closing() && !g.save.pending(), "disablesave: told at once");
        g.m.disabled = false;
        g.Press(false, false);
        Check(g.ended == Step::kFailed && !g.save.closing(), "what was to be saved is not ready");
    }
    {
        Game g;
        g.Press(false);
        g.m.off = true;  // went on without saving
        g.Frames(2);
        Check(g.ended == Step::kFailed, "carried on without saving fails");
    }

    {
        Game g;
        g.Press(false);
        g.Frames(5);
        g.save.Handled(false, false);  // the game's own event, after ours is written
        g.Frames(30);
        Check(g.ended == Step::kSaved, "a written save is not refused afterwards");
    }

    {
        // The menu shut again, the game autosaves: nothing was asked, so its own
        // choice stands.
        Game g;
        g.m.off = true;
        g.Press(false);
        g.Frames(30);
        const uint32_t written = g.m.written;
        g.m.Start();
        g.Frames(30);
        Check(g.m.written == written && g.m.off && !g.save.pending(), "an autosave after a press writes nothing");
    }
    {
        Game g;
        g.m.off = true;
        g.Press(false);
        g.Frames(5);
        g.m.off = false;  // Autosave turned on in the options
        g.save.Chosen();
        g.Frames(30);
        Check(g.ended == Step::kSaved && !g.m.off, "Autosave turned on while lifted stays on");
    }
    {
        // The game's row, as tune/ui/pausemenu.sc.xml has it.
        const std::string row =
            "<state id=\"PM_Save\"  desc=\"Save (Dev Only)\">  <transition event=\"uinput.action_pressed\" "
            "target=\"game.sendMcEvent('CAREER_AUTOSAVE')\" ></transition></state>\r\n";
        const std::string other = "<state id=\"PM_ChooseTOD\"><transition event=\"uinput.action_pressed\" "
                                  "target=\"stackPush(TodMenu)\"></transition></state>\r\n";
        std::string text = other + row + other;
        Check(mc::player_save::AmendPauseMenu(text), "the game's save row is amended");
        const size_t ours = text.find("sendMcEvent('RX_PAUSE_SAVE')");
        const size_t theirs = text.find("sendMcEvent('CAREER_AUTOSAVE')");
        Check(ours != std::string::npos && theirs != std::string::npos && ours < theirs, "ours first, then the save");
        Check(text.find("target=\"game.send") == std::string::npos, "the save is sent once");
        Check(text.compare(0, other.size(), other) == 0 && text.compare(text.size() - other.size(), other.size(), other) == 0,
              "other rows are left alone");
        const std::string once = text;
        Check(!mc::player_save::AmendPauseMenu(text) && text == once, "not amended twice");
        std::string mod = "<state id=\"PM_Save\"></state>" + row.substr(row.find("<transition"));
        const std::string before = mod;
        Check(!mc::player_save::AmendPauseMenu(mod) && mod == before, "a row without the save is left alone");

        // A mod's pause menu: Unix line ends, extra rows around the save row.
        std::string lf = "<scxml>\n"
                         "<state id=\"PM_Else\"><transition event=\"uinput.action_pressed\" "
                         "target=\"stackPush(Other)\"></transition></state>\n"
                         "<state id=\"PM_Save\" desc=\"Save\">\n"
                         "<transition event=\"uinput.action_pressed\" "
                         "target=\"game.sendMcEvent('CAREER_AUTOSAVE')\" ></transition>\n"
                         "</state>\n</scxml>\n";
        std::string why;
        Check(mc::player_save::AmendPauseMenu(lf, &why) && why.empty() &&
                  lf.find("RX_PAUSE_SAVE") != std::string::npos,
              "a mod's pause menu with LF line ends is amended");
        Check(!mc::player_save::AmendPauseMenu(lf, &why) && !why.empty(),
              "an amended pause menu says why it is left alone");
    }

    {
        Game g;
        g.older = true;
        g.Press(false);
        Check(g.ended == Step::kAsk && g.m.saves == 0 && !g.save.pending(), "an older save: the first press saves nothing");
        g.Frames(30);
        g.Press(false);
        g.Frames(30);
        Check(g.ended == Step::kSaved && g.m.saves == 1, "the second press saves");
    }
    {
        Game g;
        g.older = true;
        g.m.off = true;
        g.Press(true);
        g.Frames(5);
        Check(g.ended == Step::kAsk && g.m.saves == 0 && g.m.off, "quit asks too, and leaves Autosave off");
        g.save.Left();
        g.Press(true);
        Check(g.ended == Step::kAsk && g.m.saves == 0, "asked again after the menu was left");
        g.Press(true, false);
        Check(g.ended == Step::kFailed && g.m.saves == 0, "no copy of the old save: not replaced");
    }
    {
        Game g;
        g.older = true;
        g.save.Request(false, true, [&] { SaveState s = g.m.State(); s.older = true; return s; }());
        g.Frames(20);  // the row's event never came
        g.older = false;
        g.Event();
        Check(g.m.saves == 1, "a later autosave of the game's is not swallowed");
    }
    {
        Game g;
        g.m.writing = 4;  // a save under way at the press, then the session refuses
        g.Press(false);
        g.refuses = true;
        g.Frames(60);
        Check(g.ended == Step::kRefused && g.m.saves == 0, "the waited-for save is refused as a press would be");
    }

    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
