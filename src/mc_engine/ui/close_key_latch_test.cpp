// The online window's key closing it: once per press, not the press that opened it, not while typing.
//
// Build: cmake --build <build dir> --target larecomp_close_key_latch_test, then run it (exit 0 = passed).
#include <cstdio>

#include "close_key_latch.h"

namespace {

int g_failures = 0;

void Check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s\n", what);
    ++g_failures;
}

struct Window {
    larecomp::ui::CloseKeyLatch latch;
    int frame = 10;
    bool Draw(bool down, bool modifiers = true, bool typing = false) {
        return latch.Update(++frame, down, modifiers, typing);
    }
};

}  // namespace

int main() {
    {
        Window w;
        Check(!w.Draw(true) && !w.Draw(true) && !w.Draw(false), "the press that opened the window does not close it");
        Check(!w.Draw(true), "nothing happens on the second press");
        Check(!w.Draw(true) && !w.Draw(true), "or while it is held");
        Check(w.Draw(false), "its release closes the window");
        Check(!w.Draw(false), "once");
    }
    {
        Window w;
        w.Draw(false);
        w.Draw(true);
        Check(w.Draw(false), "opened by the mouse or the pad: one press closes");
        w.frame += 100;
        Check(!w.Draw(true) && !w.Draw(false), "opened again: the key that is down is waited out");
    }
    {
        Window w;
        w.Draw(false);
        Check(!w.Draw(true, true, true) && !w.Draw(false, true, true), "not while a text field is typed in");
        w.Draw(false);
        w.Draw(true, true, true);
        Check(!w.Draw(true) && !w.Draw(false), "nor for a press that began in the text field");
        w.Draw(true);
        Check(w.Draw(false), "the next press counts");
    }
    {
        Window w;
        w.Draw(false);
        Check(!w.Draw(true, false) && !w.Draw(true) && !w.Draw(false), "other modifiers than the binding's do nothing");
    }
    std::printf("close key latch: %d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
