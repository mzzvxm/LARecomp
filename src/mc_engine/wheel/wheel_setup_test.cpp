// The steering wheel setup (wheel_setup_core.h) driven with made-up devices: no window, SDL or game. Exit 0 =
// passed.

#include "wheel_setup_core.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace larecomp::wheel;
using setup::Mode;
using setup::Step;

namespace {

int g_failed = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_failed;                                                \
        }                                                              \
    } while (0)

struct Fake : multi::Input {
    std::vector<int> axis;
    std::vector<bool> button;
    int hats = 0, hat = 0;
    Fake(int axes, int buttons) : axis(size_t(axes), 0), button(size_t(buttons), false) {}
    int Axes() const override { return int(axis.size()); }
    int Buttons() const override { return int(button.size()); }
    int Hats() const override { return hats; }
    int Axis(int i) const override { return axis[size_t(i)]; }
    bool Button(int i) const override { return button[size_t(i)]; }
    int Hat(int) const override { return hat; }
};

const multi::Id kBase{0x0483, 0xa355}, kPedals{0x30b7, 0x1001}, kRim{0x0483, 0x0100};

struct Rig {
    Fake base{2, 0}, pedals{3, 4}, rim{0, 16};
    std::vector<setup::Device> devices{{&base, kBase, "base"}, {&pedals, kPedals, "pedals"}, {&rim, kRim, "rim"}};
    setup::Machine m;
    int64_t now = 0;
    void Run(int ms) {
        for (int i = 0; i < ms; i += 16) m.Update(devices, now += 16);
    }
    // Press and let go, from wherever the pedal rests.
    void Pedal(Fake& on, int axis, int from, int to) {
        Run(50);  // the step has seen the pedal at rest
        for (int k = 1; k <= 4; ++k) {
            on.axis[size_t(axis)] = from + (to - from) * k / 4;
            Run(60);
        }
        Run(1500);  // held: not taken while it is down
        on.axis[size_t(axis)] = from;
        Run(900);
    }
    void Press(Fake& on, int button) {
        Run(50);
        on.button[size_t(button)] = true;
        Run(100);
        on.button[size_t(button)] = false;
        Run(100);
    }
    void Steer(bool inverted = false) {
        Run(100);
        m.Next();  // held straight
        Run(100);
        base.axis[0] = inverted ? 30000 : -30000;
        Run(1200);
        base.axis[0] = inverted ? -30000 : 30000;
        Run(1200);
        base.axis[0] = 0;
    }
};

bool Has(const std::string& text, const std::string& line) { return text.find(line + "\n") != std::string::npos; }

// Everything, with the pedals on their own device (which has sent nothing until first pressed) and the paddles
// on a rim.
void Everything() {
    Rig r;
    r.m.Open(false);
    CHECK(r.m.step() == Step::kCentre && !r.m.Can().back && !r.m.Can().skip);
    r.Run(100);
    r.m.Next();
    r.Run(5000);  // no clock: it waits
    CHECK(r.m.step() == Step::kLeft);
    r.base.axis[0] = -3000;  // a nudge is not a turn
    r.Run(2000);
    CHECK(r.m.step() == Step::kLeft);
    r.base.axis[0] = -30000;
    r.Run(500);
    CHECK(r.m.step() == Step::kLeft);  // not held long enough yet
    r.Run(700);
    CHECK(r.m.step() == Step::kRight);
    r.Run(3000);
    CHECK(r.m.step() == Step::kRight);
    r.base.axis[0] = 30000;
    r.Run(1200);
    CHECK(r.m.step() == Step::kRotation);
    r.base.axis[0] = 0;
    r.m.SetRotation(540);
    r.m.Next();
    CHECK(r.m.step() == Step::kThrottle);
    r.Run(3000);
    CHECK(r.m.step() == Step::kThrottle);

    // The first press makes every pedal report at once.
    r.pedals.axis = {-32768, -32768, -32768};
    r.Run(50);
    r.pedals.axis[1] = -10000;
    r.Run(100);
    r.pedals.axis[1] = 32767;
    r.Run(2000);
    CHECK(r.m.step() == Step::kThrottle);  // held down: waits for the foot to come off
    r.pedals.axis[1] = -32768;
    r.Run(900);
    CHECK(r.m.step() == Step::kBrake);
    CHECK(r.m.draft().pedal[0].dev == kPedals && r.m.draft().pedal[0].axis == 1);
    CHECK(r.m.draft().pedal[0].rest == -32768 && r.m.draft().pedal[0].full == 32767);

    r.Pedal(r.pedals, 2, -32768, 30000);
    CHECK(r.m.step() == Step::kClutch);
    r.m.Skip();
    CHECK(r.m.step() == Step::kButton);
    r.Press(r.rim, 4);  // RB
    r.Press(r.rim, 5);  // LB
    r.Press(r.rim, 5);  // already used
    CHECK(r.m.step() == Step::kButton && !r.m.Note().empty());
    r.Press(r.pedals, 0);  // A, on the pedal set's handbrake
    r.m.Back();
    r.Press(r.rim, 2);  // A again, another button
    for (int i = 3; i < setup::kButtonCount; ++i) r.m.Skip();
    CHECK(r.m.step() == Step::kGear);
    r.Run(50);
    r.rim.button[9] = true;  // 1st, stays in
    r.Run(100);
    CHECK(r.m.step() == Step::kGear);
    r.rim.button[9] = false;  // through neutral
    r.Run(50);
    r.rim.button[10] = true;
    r.Run(100);
    r.rim.button[10] = false;
    r.m.Skip();  // no more forward gears
    r.Press(r.rim, 15);
    CHECK(r.m.step() == Step::kDone);
    r.m.Next();
    CHECK(r.m.closed() && r.m.saved());

    const std::string ini = setup::Apply("[046d:c24f]\nsteer_axis = 0\n", "0483:a355", r.m.draft(), Mode::kEverything, "base");
    CHECK(Has(ini, "[046d:c24f]") && Has(ini, "[0483:a355]") && Has(ini, "steer_axis = 0") && Has(ini, "device_range = 540"));
    CHECK(Has(ini, "throttle_other = 30b7:1001 axis 1 rest -32768 full 32767"));
    CHECK(Has(ini, "brake_other = 30b7:1001 axis 2 rest -32768 full 30000"));
    CHECK(ini.find("throttle_axis") == std::string::npos);
    CHECK(Has(ini, "button_other.0483:0100.4 = RB") && Has(ini, "button_other.0483:0100.5 = LB") &&
          Has(ini, "button_other.0483:0100.2 = A"));
    CHECK(Has(ini, "gear_other.1 = 0483:0100 9") && Has(ini, "gear_other.2 = 0483:0100 10") &&
          Has(ini, "gear_other.r = 0483:0100 15"));
}

// One device for everything writes the same keys as before.
void OneDevice() {
    Fake wheel(4, 8);
    wheel.axis = {0, 32767, 32767, 32767};
    Rig r;
    r.devices = {{&wheel, kBase, "wheel"}};
    r.m.Open(false);
    r.Run(100);
    r.m.Next();
    r.Run(100);
    wheel.axis[0] = -30000;
    r.Run(1200);
    wheel.axis[0] = 30000;
    r.Run(1200);
    wheel.axis[0] = 0;
    r.m.Next();
    r.Pedal(wheel, 2, 32767, -32768);  // counts down
    r.Pedal(wheel, 3, 32767, -32768);
    r.Pedal(wheel, 1, 32767, -32768);
    CHECK(r.m.step() == Step::kButton);
    r.Press(wheel, 4);
    const std::string lines = setup::Lines(r.m.draft(), Mode::kEverything, "wheel");
    CHECK(Has(lines, "throttle_axis = 2") && Has(lines, "throttle_rest = 32767") && Has(lines, "throttle_full = -32768"));
    CHECK(Has(lines, "brake_axis = 3") && Has(lines, "clutch_axis = 1") && Has(lines, "button.4 = RB"));
    CHECK(lines.find("_other") == std::string::npos);
    r.m.Cancel();
    CHECK(r.m.closed() && !r.m.saved());
}

// One axis for both pedals, resting in the middle, on a device of its own.
void Combined() {
    Rig r;
    r.pedals.axis = {0, 0, 0};
    r.m.Open(false);
    r.Steer(true);
    CHECK(r.m.draft().invert_steer);
    r.m.Skip();  // rotation
    r.Pedal(r.pedals, 0, 0, 32767);
    CHECK(r.m.step() == Step::kBrake);
    r.Pedal(r.pedals, 0, 0, -32768);
    CHECK(r.m.step() == Step::kClutch && r.m.draft().combined);
    const std::string lines = setup::Lines(r.m.draft(), Mode::kPedals, "");
    CHECK(Has(lines, "combined_pedals = 1") && Has(lines, "throttle_other = 30b7:1001 axis 0 rest 0 full 32767"));
    CHECK(lines.find("brake") == std::string::npos);
}

void PartsAndStartPage() {
    const std::string ini =
        "[0483:a355]\nname = base\nsteer_axis = 0\nsteer_center = 40\ndevice_range = 540\nthrottle_axis = 1\n"
        "button.3 = A\nsetup = declined\n\n[046d:c24f]\nsteer_axis = 0\n";
    Rig r;
    r.m.Open(true, kBase, 0);
    CHECK(r.m.step() == Step::kStart);
    r.m.Test();
    CHECK(r.m.step() == Step::kTest && r.m.Can().back);
    r.m.Back();
    CHECK(r.m.step() == Step::kStart);

    r.m.Choose(Mode::kCentre);
    r.base.axis[0] = 25000;
    r.Run(100);
    r.m.Next();
    CHECK(r.m.step() == Step::kCentre && !r.m.Note().empty());
    r.base.axis[0] = -512;
    r.Run(100);
    r.m.Next();
    CHECK(r.m.step() == Step::kDone);
    std::string out = setup::Apply(ini, "0483:a355", r.m.draft(), Mode::kCentre, "base");
    CHECK(Has(out, "steer_center = -512") && !Has(out, "steer_center = 40") && Has(out, "throttle_axis = 1") &&
          Has(out, "button.3 = A") && Has(out, "device_range = 540") && !Has(out, "setup = declined") &&
          Has(out, "[046d:c24f]"));

    r.base.axis[0] = 0;
    r.pedals.axis = {-32768, -32768, -32768};
    r.m.Open(true, kBase, 0);
    r.m.Choose(Mode::kPedals);
    CHECK(r.m.step() == Step::kThrottle && r.m.Can().back);
    r.Run(100);
    r.base.axis[0] = 20000;  // turning the wheel is not a pedal
    r.Run(1500);
    CHECK(r.m.step() == Step::kThrottle);
    r.base.axis[0] = 0;
    r.Pedal(r.pedals, 0, -32768, 32767);
    r.Pedal(r.pedals, 1, -32768, 32767);
    r.m.Skip();
    CHECK(r.m.step() == Step::kDone);
    out = setup::Apply(ini, "0483:a355", r.m.draft(), Mode::kPedals, "base");
    CHECK(!Has(out, "throttle_axis = 1") && Has(out, "steer_center = 40") && Has(out, "button.3 = A") &&
          Has(out, "throttle_other = 30b7:1001 axis 0 rest -32768 full 32767"));

    r.m.Open(true, kBase, 0);
    r.m.Choose(Mode::kButtons);
    CHECK(r.m.step() == Step::kButton);
    r.Run(50);
    r.Press(r.rim, 1);
    for (int i = 1; i < setup::kButtonCount; ++i) r.m.Skip();
    r.m.Skip();  // no shifter
    CHECK(r.m.step() == Step::kDone);
    out = setup::Apply(ini, "0483:a355", r.m.draft(), Mode::kButtons, "base");
    // A was skipped, so what it had stays.
    CHECK(Has(out, "button.3 = A") && Has(out, "button_other.0483:0100.1 = RB") && Has(out, "throttle_axis = 1"));
}

void NoWheelAndPlugging() {
    Rig r;
    const std::vector<setup::Device> all = r.devices;
    r.devices.clear();
    r.m.Open(false);
    r.Run(100);
    CHECK(r.m.step() == Step::kNoWheel && !r.m.Can().next && r.m.Can().cancel);
    r.devices = {all[0]};
    r.Run(100);
    CHECK(r.m.step() == Step::kCentre);
    r.Steer();
    r.m.Next();
    CHECK(r.m.step() == Step::kThrottle);
    r.devices = all;  // the pedals are plugged in during the step
    r.pedals.axis = {-32768, -32768, -32768};
    r.Run(100);
    r.Pedal(r.pedals, 0, -32768, 32767);
    CHECK(r.m.step() == Step::kBrake);
    // Two pedals at once teaches nothing.
    r.pedals.axis[1] = r.pedals.axis[2] = 32767;
    r.Run(300);
    CHECK(r.m.step() == Step::kBrake && !r.m.Note().empty());
    r.pedals.axis[1] = r.pedals.axis[2] = -32768;
    r.Run(1500);
    r.Pedal(r.pedals, 1, -32768, 32767);
    CHECK(r.m.step() == Step::kClutch);
    r.m.Back();
    CHECK(r.m.step() == Step::kBrake && !r.m.draft().pedal[1].Set() && r.m.draft().pedal[0].Set());
}

// The question a new wheel gets.
void Question() {
    Rig r;
    r.m.Ask();
    r.Run(100);
    CHECK(r.m.step() == Step::kAsk && r.m.Can().next && r.m.Can().skip && !r.m.Can().back);
    r.m.Skip();
    CHECK(r.m.closed() && r.m.declined() && !r.m.saved());
    r.m.Ask();
    r.m.Next();
    CHECK(r.m.step() == Step::kCentre && !r.m.declined() && r.m.Can().back);
    r.m.Cancel();
    CHECK(r.m.closed() && !r.m.declined() && !r.m.saved());
}

// One axis for both pedals that goes down with the accelerator: driving has to turn it round.
void CombinedDropping() {
    for (const int gas : {32767, -32767}) {
        Rig r;
        r.pedals.axis = {0, 0, 0};
        r.m.Open(false);
        r.Steer();
        r.m.Skip();  // rotation
        r.Pedal(r.pedals, 0, 0, gas);
        r.Pedal(r.pedals, 0, 0, -gas);
        CHECK(r.m.draft().combined);
        const std::string lines = setup::Lines(r.m.draft(), Mode::kPedals, "");
        CHECK(Has(lines, "combined_pedals = 1") && Has(lines, "invert_throttle = 1") == (gas < 0));
    }
}

// Setting up a part again keeps what the player skips.
void SkippedStays() {
    const std::string ini =
        "[0483:a355]\nsteer_axis = 0\ndevice_range = 540\nclutch_axis = 3\nbutton.1 = A\nbutton.7 = Y\n"
        "button_other.0483:0100.4 = RB\ngear.1 = 8\ngear_other.r = 0483:0100 15\n";
    Rig r;
    r.m.Open(true, kBase, 0, 540);
    r.m.Choose(Mode::kButtons);
    r.m.Skip();         // RB: the paddle on the rim stays
    r.m.Skip();         // LB
    r.Press(r.rim, 2);  // A moves to the rim
    for (int i = 3; i < setup::kButtonCount; ++i) r.m.Skip();
    r.m.Skip();  // no shifter: the saved one stays
    CHECK(r.m.step() == Step::kDone);
    std::string out = setup::Apply(ini, "0483:a355", r.m.draft(), Mode::kButtons, "base");
    CHECK(!Has(out, "button.1 = A") && Has(out, "button_other.0483:0100.2 = A") && Has(out, "button.7 = Y"));
    CHECK(Has(out, "button_other.0483:0100.4 = RB") && Has(out, "gear.1 = 8") &&
          Has(out, "gear_other.r = 0483:0100 15"));

    r.pedals.axis = {-32768, -32768, -32768};
    r.m.Open(true, kBase, 0, 540);
    r.m.Choose(Mode::kPedals);
    r.Pedal(r.pedals, 0, -32768, 32767);
    r.Pedal(r.pedals, 1, -32768, 32767);
    r.m.Skip();  // clutch
    out = setup::Apply(ini, "0483:a355", r.m.draft(), Mode::kPedals, "base");
    CHECK(Has(out, "clutch_axis = 3"));

    // The saved angle is shown, and kept when the page is skipped.
    r.base.axis[0] = 0;
    r.m.Open(true, kBase, 0, 540);
    r.m.Choose(Mode::kEverything);
    CHECK(r.m.draft().rotation == 540);
    r.Steer();
    r.m.Skip();
    CHECK(r.m.draft().rotation == 540);
}

void SaveFails() {
    Rig r;
    r.m.Open(true, kBase, 0);
    r.m.Choose(Mode::kCentre);
    r.Run(100);
    r.m.Next();
    r.m.Next();
    CHECK(r.m.closed() && r.m.saved());
    r.m.SaveFailed();
    CHECK(r.m.step() == Step::kDone && !r.m.saved() && !r.m.Note().empty() && r.m.Can().next && r.m.Can().back);
}

// A wheel and nothing else: its buttons and D-pad work every page.
void WheelAlone() {
    Fake wheel(4, 8);
    wheel.hats = 1;
    wheel.axis = {0, 32767, 32767, 32767};
    Rig r;
    r.devices = {{&wheel, kBase, "wheel"}};
    auto hat = [&](int bits) {
        r.Run(50);
        wheel.hat = bits;
        r.Run(100);
        wheel.hat = 0;
        r.Run(100);
    };
    auto hold = [&](int button) {
        r.Run(50);
        wheel.button[size_t(button)] = true;
        r.Run(2300);
        wheel.button[size_t(button)] = false;
        r.Run(100);
    };
    const int up = 1, down = 4, left = 8;

    // The question ignores buttons pressed to get past the intro, and holding one is "Not now".
    r.m.Ask();
    r.Press(wheel, 0);
    CHECK(r.m.step() == Step::kAsk);
    r.Run(3000);
    hold(0);
    CHECK(r.m.closed() && !r.m.declined());
    r.m.Ask();
    r.Run(3200);
    r.Press(wheel, 0);
    CHECK(r.m.step() == Step::kCentre && !r.m.Hint().empty());

    r.Press(wheel, 0);
    CHECK(r.m.step() == Step::kLeft);
    hat(left);
    CHECK(r.m.step() == Step::kCentre);
    r.Press(wheel, 0);
    wheel.axis[0] = -30000;
    r.Run(1200);
    wheel.axis[0] = 30000;
    r.Run(1200);
    wheel.axis[0] = 0;
    CHECK(r.m.step() == Step::kRotation);
    hat(up);
    CHECK(r.m.draft().rotation == 540);
    hat(down);
    hat(down);
    CHECK(r.m.draft().rotation == 1080);
    r.Press(wheel, 0);
    CHECK(r.m.step() == Step::kThrottle);
    r.Pedal(wheel, 2, 32767, -32768);
    r.Pedal(wheel, 3, 32767, -32768);
    CHECK(r.m.step() == Step::kClutch);
    r.Run(50);
    wheel.button[0] = true;
    r.Run(1000);
    CHECK(r.m.step() == Step::kClutch);  // not yet two seconds
    r.Run(1300);
    CHECK(r.m.step() == Step::kButton);  // skipped
    r.Run(3000);
    CHECK(r.m.step() == Step::kButton && !r.m.draft().button[0].Set());  // still held: nothing more
    wheel.button[0] = false;
    r.Run(100);
    CHECK(!r.m.draft().button[0].Set());  // and its release is no answer
    r.Press(wheel, 4);                    // RB
    hold(4);                              // LB skipped
    CHECK(r.m.draft().button[0].button == 4 && !r.m.draft().button[1].Set());
    for (int i = 2; i < setup::kButtonCount; ++i) hold(5);
    CHECK(r.m.step() == Step::kGear);
    hat(down);  // no shifter
    CHECK(r.m.step() == Step::kDone);
    r.Press(wheel, 0);
    CHECK(r.m.closed() && r.m.saved());

    r.m.Open(true, kBase, 0);
    r.Run(100);
    hat(up);
    CHECK(r.m.Cursor() == setup::kStartRows - 1);
    r.Press(wheel, 0);
    CHECK(r.m.step() == Step::kTest);
    r.Press(wheel, 0);  // being tried out
    hat(left);
    CHECK(r.m.step() == Step::kTest);
    hold(0);
    CHECK(r.m.step() == Step::kStart);
    hat(down);  // round from the last row to the first
    hat(down);
    CHECK(r.m.Cursor() == 1);
    r.Press(wheel, 0);
    CHECK(r.m.step() == Step::kCentre && r.m.mode() == Mode::kCentre);
    hat(left);
    hat(left);
    CHECK(r.m.closed() || r.m.step() == Step::kStart);
}

}  // namespace

int main() {
    Everything();
    OneDevice();
    Combined();
    PartsAndStartPage();
    NoWheelAndPlugging();
    Question();
    CombinedDropping();
    SkippedStays();
    SaveFails();
    WheelAlone();
    std::printf(g_failed ? "%d check(s) failed\n" : "wheel_setup_test: passed\n", g_failed);
    return g_failed ? 1 : 0;
}
