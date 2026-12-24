// Standalone tests for the rule that swallows the keys and clicks Steam sends for a Steam Controller's own presses
// (steam_echo_core.h), with the keyboard's latch and the binding capture behind it.
// Build: cmake --build <build dir> --target larecomp_steam_echo_test, then run it; exit 0 = passed.

#include <cstdio>

#include "kbm_input.h"
#include "mc_engine/menus/keyboard_capture.h"
#include "steam_echo_core.h"

using namespace larecomp::input;

namespace {

int g_checks = 0;
int g_failed = 0;

#define CHECK(cond)                                                      \
    do {                                                                 \
        ++g_checks;                                                      \
        if (!(cond)) {                                                   \
            ++g_failed;                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                \
    } while (0)

constexpr uint32_t kPad = 7;
constexpr int kA = 0, kUp = 11;
constexpr int kLeftX = 0, kRightTrigger = 5;
constexpr int kEsc = 0x1B, kW = 0x57, kArrowUp = 0x26, kClick = 0x01;

void TestVendor() {
    CHECK(IsDirectValvePad(0x28DE, 0x1304));  // the 2026 Steam Controller
    CHECK(IsDirectValvePad(0x28DE, 0x1205));  // the Deck's own controls
    CHECK(!IsDirectValvePad(0x28DE, 0x11FF));  // Steam's virtual pad
    CHECK(!IsDirectValvePad(0x045E, 0x028E));  // an Xbox 360 pad, or Steam Input's on Windows
    CHECK(!IsDirectValvePad(0x054C, 0x0CE6));
}

void TestEchoAfterAndTogether() {
    SteamEchoGate g;
    g.Control(kPad, kA, true, 1000);
    CHECK(g.KeyDown(kEsc, false, 1000));  // together
    CHECK(g.KeyDown(kEsc, true, 1400));   // its repeats
    g.Control(kPad, kA, false, 1500);
    CHECK(g.KeyUp(kEsc));    // and its release: no lone key-up
    CHECK(!g.KeyUp(kEsc));   // once

    g.Axis(kPad, kRightTrigger, 30000, true, 3000);
    CHECK(g.KeyDown(kClick, false, 3012));
    CHECK(g.KeyUp(kClick));  // released while the trigger is still pulled
    CHECK(g.KeyDown(kClick, false, 9000));  // held for seconds: still the pad's
    g.Axis(kPad, kRightTrigger, 0, true, 9100);
    CHECK(g.KeyUp(kClick));  // released after the pad let go

    // A tap shorter than Steam is slow: the key comes after the pad's release.
    g.Control(kPad, kUp, true, 12000);
    g.Control(kPad, kUp, false, 12020);
    CHECK(g.KeyDown(kArrowUp, false, 12030));
    CHECK(g.KeyUp(kArrowUp));
}

void TestIdlePad() {
    SteamEchoGate g;
    CHECK(!g.KeyDown(kW, false, 10));  // no pad has done anything
    CHECK(!g.KeyUp(kW));
    g.Control(kPad, kA, true, 1000);
    g.Control(kPad, kA, false, 1050);
    CHECK(g.KeyDown(kW, false, 1050 + kEchoAfterMs));
    CHECK(g.KeyUp(kW));
    CHECK(!g.KeyDown(kW, false, 1051 + kEchoAfterMs));  // idle again
    CHECK(!g.KeyDown(kW, true, 2000));                  // a real held key repeats
    CHECK(!g.KeyUp(kW));
    // A resting stick's drift is no use of the pad.
    g.Axis(kPad, kLeftX, 5000, false, 3000);
    CHECK(!g.KeyDown(kW, false, 3000));
    g.Axis(kPad, kLeftX, -20000, false, 4000);
    CHECK(g.KeyDown(kArrowUp, false, 4001));
    g.Axis(kPad, kLeftX, -7000, false, 4002);  // inside the hysteresis: still held
    CHECK(g.KeyDown(kEsc, false, 6000));
    g.Axis(kPad, kLeftX, 0, false, 6500);
    CHECK(!g.KeyDown(kW, false, 7000));
}

void TestRealKeyHeldWhilePadPressed() {
    SteamEchoGate g;
    larecomp::kbm::KeyLatch latch;
    CHECK(!g.KeyDown(kW, false, 1000));
    latch.Down(kW, false);
    CHECK(g.Control(kPad, kA, true, 2000).empty());  // held long before: not taken back
    CHECK(!g.KeyDown(kW, true, 2100));               // goes on repeating
    CHECK(latch.Poll().Test(kW));
    g.Control(kPad, kA, false, 2200);
    CHECK(!g.KeyUp(kW));  // released as usual
}

void TestEchoBeforeThePad() {
    SteamEchoGate g;
    larecomp::kbm::KeyLatch latch;
    CHECK(!g.KeyDown(kEsc, false, 1000));
    latch.Down(kEsc, false);
    const std::vector<int> back = g.Control(kPad, kA, true, 1000 + kEchoBeforeMs);
    CHECK(back.size() == 1 && back[0] == kEsc);
    for (const int id : back) latch.Cancel(id);
    CHECK(!latch.Poll().Test(kEsc));        // the game never sees it
    CHECK(g.KeyDown(kEsc, true, 1500));     // nor its repeats
    CHECK(!g.KeyUp(kEsc));                  // the release goes through: the press did reach the listeners
    latch.Up(kEsc);
    CHECK(!latch.Poll().Test(kEsc));
    // Too long before: a key of its own.
    g.Control(kPad, kA, false, 2000);
    CHECK(!g.KeyDown(kW, false, 3000));
    CHECK(g.Control(kPad, kA, true, 3001 + kEchoBeforeMs).empty());
    CHECK(!g.KeyUp(kW));
}

void TestReleaseOrder() {
    SteamEchoGate g;
    g.Control(kPad, kA, true, 1000);
    g.Control(kPad, kUp, true, 1001);
    CHECK(g.KeyDown(kEsc, false, 1002));
    CHECK(g.KeyDown(kArrowUp, false, 1003));
    g.Control(kPad, kA, false, 1200);
    CHECK(g.KeyUp(kArrowUp));  // in any order
    CHECK(g.KeyUp(kEsc));
    g.Control(kPad, kUp, false, 1300);
    // A swallowed key whose release was never heard (the window lost the focus): the next real press is its own.
    g.Control(kPad, kA, true, 2000);
    CHECK(g.KeyDown(kEsc, false, 2001));
    g.Control(kPad, kA, false, 2100);
    CHECK(!g.KeyDown(kEsc, false, 5000));
    CHECK(!g.KeyUp(kEsc));
}

void TestRebinding() {
    SteamEchoGate g;
    larecomp::keyboard_menu::CaptureGate capture;
    // The echo after the pad never reaches the capture: the glue asks the rule first.
    capture.begin();
    g.Control(kPad, kA, true, 1000);
    CHECK(g.KeyDown(kEsc, false, 1001));
    CHECK(capture.take() == 0);
    g.Control(kPad, kA, false, 1100);
    CHECK(g.KeyUp(kEsc));
    // Then the player's own key is bound.
    CHECK(!g.KeyDown(kW, false, 2000));
    capture.event(kW, true, false);
    CHECK(capture.take() == kW);
    capture.event(kW, false, false);
    capture.finish();
    // The echo before the pad is taken out of the capture, which goes on waiting.
    capture.begin();
    CHECK(!g.KeyDown(kClick, false, 5000));
    capture.event(kClick, true, false);
    for (const int id : g.Control(kPad, kA, true, 5005)) capture.retract(id);
    CHECK(capture.take() == 0 && capture.active());
    g.Control(kPad, kA, false, 5100);
    CHECK(!g.KeyUp(kClick));
    capture.event(kClick, false, false);
    CHECK(!g.KeyDown(kW, false, 6000));
    capture.event(kW, true, false);
    CHECK(capture.take() == kW);
}

void TestPads() {
    SteamEchoGate g;
    g.Control(kPad, kA, true, 1000);
    g.Control(kPad + 1, kUp, true, 1000);
    g.Control(kPad, kA, false, 1100);
    CHECK(g.KeyDown(kW, false, 2000));  // the other one is still held
    g.PadGone(kPad + 1);                // unplugged while held
    CHECK(!g.KeyDown(kEsc, false, 3000));
    CHECK(g.Control(99, kA, false, 4000).empty());  // a release of a pad never seen
}

}  // namespace

int main() {
    TestVendor();
    TestEchoAfterAndTogether();
    TestIdlePad();
    TestRealKeyHeldWhilePadPressed();
    TestEchoBeforeThePad();
    TestReleaseOrder();
    TestRebinding();
    TestPads();
    std::printf("steam_echo_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
