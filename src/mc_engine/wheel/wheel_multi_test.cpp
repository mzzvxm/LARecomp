// Pedals, buttons and a shifter on their own devices (wheel_multi_core.h), with made-up devices: no SDL,
// DirectInput or game. Exit 0 = passed.

#include "wheel_multi_core.h"

#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

using namespace larecomp::wheel::multi;

namespace {

int g_failed = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_failed;                                                \
        }                                                              \
    } while (0)

bool Near(float a, float b) { return std::fabs(a - b) < 0.01f; }

struct Fake : Input {
    std::vector<int> axis;
    std::vector<bool> button;
    std::vector<int> hat;
    Fake(int axes, int buttons, int hats = 0) : axis(size_t(axes), 0), button(size_t(buttons), false), hat(size_t(hats), 0) {}
    int Axes() const override { return int(axis.size()); }
    int Buttons() const override { return int(button.size()); }
    int Hats() const override { return int(hat.size()); }
    int Axis(int i) const override { return axis[size_t(i)]; }
    bool Button(int i) const override { return button[size_t(i)]; }
    int Hat(int i) const override { return hat[size_t(i)]; }
};

// A clock that moves only when the setup sleeps, with something happening to the devices as it does.
struct Script : Env {
    int64_t now = 0;
    std::function<void(int64_t)> at;
    void Update() override {
        if (at) at(now);
    }
    void Sleep(int ms) override { now += ms; }
    int64_t NowMs() override { return now; }
};

const Id kPedals{0x30b7, 0x1001};
const Id kRim{0x0483, 0x0100};

void Profile() {
    Others o;
    CHECK(o.ApplyKey("throttle_other", "30b7:1001 axis 1 rest -32768 full 32767"));
    CHECK(o.ApplyKey("brake_other", "30b7:1001 axis 2"));
    CHECK(o.ApplyKey("button_other.0483:0100.3", "A"));
    CHECK(o.ApplyKey("gear_other.r", "0483:0100 7"));
    CHECK(o.ApplyKey("gear_other.2", "0483:0100 5"));
    CHECK(o.pedal[0].Set() && o.pedal[0].dev == kPedals && o.pedal[0].axis == 1 && o.pedal[0].rest == -32768 &&
          o.pedal[0].full == 32767);
    CHECK(o.pedal[1].Set() && o.pedal[1].rest == INT_MIN && o.pedal[1].full == INT_MIN);
    CHECK(!o.pedal[2].Set());
    CHECK(o.buttons.size() == 1 && o.buttons[0].dev == kRim && o.buttons[0].button == 3 && o.buttons[0].action == "A");
    CHECK(o.gear[0].Set() && o.gear[0].button == 7 && o.gear[2].button == 5);
    CHECK(o.Devices().size() == 2);

    Others back;
    const std::string lines = o.Lines();
    size_t at = 0;
    while (at < lines.size()) {
        const size_t nl = lines.find('\n', at);
        const std::string line = lines.substr(at, nl - at);
        const size_t eq = line.find(" = ");
        CHECK(back.ApplyKey(line.substr(0, eq), line.substr(eq + 3)));
        // A game from before these keys reads "button.N" and "gear.N" by their first letters and the pedals by
        // name: none of ours may look like one of those.
        CHECK(line.rfind("button.", 0) != 0 && line.rfind("gear.", 0) != 0);
        CHECK(line.rfind("throttle_axis", 0) != 0 && line.rfind("throttle_rest", 0) != 0);
        at = nl + 1;
    }
    CHECK(back.Lines() == lines);

    // Nonsense is skipped, and the keys of a one-device profile are not taken.
    Others none;
    none.ApplyKey("throttle_other", "what");
    none.ApplyKey("button_other.zz", "A");
    none.ApplyKey("gear_other.9", "0483:0100 1");
    CHECK(none.Devices().empty());
    CHECK(!none.ApplyKey("throttle_axis", "1") && !none.ApplyKey("button.4", "RB") && !none.ApplyKey("gear.1", "12"));
}

void Pedals() {
    const OtherAxis gas{kPedals, 0, -32768, 32767};
    const OtherAxis inverted{kPedals, 1, 32767, -32768};
    Fake set(3, 0);
    ReadState s;
    // Nothing sent yet: 0 is not half way down.
    s.Feed(set);
    CHECK(OtherPedal(s, &set, gas, false, true) == 0.0f);
    CHECK(OtherPedal(s, &set, inverted, false, true) == 0.0f);
    CHECK(s.Raw(set, 0) == 0);
    // At rest, half, full.
    set.axis = {-32768, 32767, 0};
    s.Feed(set);
    CHECK(Near(OtherPedal(s, &set, gas, false, true), 0.0f));
    CHECK(Near(OtherPedal(s, &set, inverted, false, true), 0.0f));
    set.axis = {0, 0, 0};
    CHECK(Near(OtherPedal(s, &set, gas, false, true), 0.5f));
    set.axis = {32767, -32768, 0};
    CHECK(Near(OtherPedal(s, &set, gas, false, true), 1.0f));
    CHECK(Near(OtherPedal(s, &set, inverted, false, true), 1.0f));
    // Unplugged or never there: released. Back again (a new state): released until it speaks.
    CHECK(OtherPedal(s, nullptr, gas, false, true) == 0.0f);
    ReadState again;
    Fake back(3, 0);
    again.Feed(back);
    CHECK(OtherPedal(again, &back, gas, false, true) == 0.0f);
    // An axis the device does not have.
    CHECK(OtherPedal(s, &set, OtherAxis{kPedals, 7, -32768, 32767}, false, true) == 0.0f);

    // A hand-written line without rest or full: the first thing sent is the rest.
    ReadState m;
    Fake plain(1, 0);
    plain.axis[0] = -32768;
    m.Feed(plain);
    plain.axis[0] = 32767;
    CHECK(Near(OtherPedal(m, &plain, OtherAxis{kPedals, 0}, false, false), 1.0f));

    // Combined: one axis, throttle one way and brake the other.
    ReadState c;
    Fake both(1, 0);
    const OtherAxis mid{kPedals, 0, 0, 32767};
    float t = 9, b = 9;
    OtherCombined(c, &both, mid, false, t, b);
    CHECK(t == 0.0f && b == 0.0f);  // rests in the middle, and reads there
    both.axis[0] = 32767;
    c.Feed(both);
    OtherCombined(c, &both, mid, false, t, b);
    CHECK(Near(t, 1.0f) && b == 0.0f);
    both.axis[0] = -32768;
    OtherCombined(c, &both, mid, false, t, b);
    CHECK(t == 0.0f && Near(b, 1.0f));
    OtherCombined(c, &both, mid, true, t, b);
    CHECK(Near(t, 1.0f) && b == 0.0f);
    OtherCombined(c, nullptr, mid, false, t, b);
    CHECK(t == 0.0f && b == 0.0f);
}

// The setup with a wheel base, a pedal set and a rim.
void Setup() {
    Fake base(2, 0), pedals(3, 4), rim(0, 12, 1);
    const std::vector<const Input*> devs{&base, &pedals, &rim};
    const std::vector<Control> steering{{0, 0}};
    Script env;

    // The pedals have sent nothing; the first press makes all three axes report at once.
    env.at = [&](int64_t t) {
        if (t >= 1000) pedals.axis = {-32768, -32768, -32768};
        if (t >= 1010) pedals.axis[1] = -1000;
        if (t >= 1100) pedals.axis[1] = 32767;
    };
    Travels moved = Watch(devs, 5000, env);
    Control at;
    CHECK(Best(moved, steering, 12000, at) == Found::kOne);
    CHECK(at.device == 1 && at.index == 1);
    CHECK(RestUnknown(moved[1][1]));
    int rest = 0, full = 0;
    RestAndFull(moved[1][1], -32768, rest, full);
    CHECK(rest == -32768 && full == 32767);

    // The same the other way round (a pedal that counts down).
    pedals.axis = {0, 0, 0};
    env.now = 0;
    env.at = [&](int64_t t) {
        if (t >= 1000) pedals.axis = {32767, 32767, 32767};
        if (t >= 1100) pedals.axis[0] = -32768;
    };
    moved = Watch(devs, 5000, env);
    CHECK(Best(moved, steering, 12000, at) == Found::kOne && at.device == 1 && at.index == 0);
    RestAndFull(moved[1][0], 32767, rest, full);
    CHECK(rest == 32767 && full == -32768);

    // Brake, with the pedals reporting by now; the steering being turned meanwhile is not a pedal.
    pedals.axis = {-32768, -32768, -32768};
    env.now = 0;
    env.at = [&](int64_t t) {
        if (t >= 500) base.axis[0] = 20000;
        if (t >= 1000) pedals.axis[2] = 30000;
    };
    moved = Watch(devs, 5000, env);
    CHECK(Best(moved, {{0, 0}, {1, 0}}, 12000, at) == Found::kOne && at.device == 1 && at.index == 2);
    CHECK(!RestUnknown(moved[1][2]));
    RestAndFull(moved[1][2], 0, rest, full);
    CHECK(rest == -32768 && full == 30000);

    // Nothing moves; two move alike.
    base.axis = {0, 0};
    pedals.axis = {-32768, -32768, -32768};
    env.at = nullptr;
    CHECK(Best(Watch(devs, 200, env), steering, 12000, at) == Found::kNothing);
    env.now = 0;
    env.at = [&](int64_t t) {
        if (t >= 50) {
            pedals.axis[0] = 100;
            base.axis[1] = 30000;
        }
    };
    CHECK(Best(Watch(devs, 200, env), steering, 12000, at) == Found::kTwoAlike);

    // A button on the rim, then one on the pedal set (a handbrake); one already taken or held does not count.
    env.now = 0;
    pedals.button[0] = true;  // held from before
    env.at = [&](int64_t t) {
        rim.button[5] = t >= 100 && t < 200;
        rim.button[6] = t >= 400 && t < 500;
    };
    CHECK(WaitButton(devs, 7000, {}, env, at) && at.device == 2 && at.index == 5);
    CHECK(WaitButton(devs, 7000, {{2, 5}}, env, at) && at.device == 2 && at.index == 6);
    pedals.button[0] = false;
    env.now = 0;
    env.at = [&](int64_t t) { pedals.button[3] = t >= 100 && t < 200; };
    CHECK(WaitButton(devs, 7000, {}, env, at) && at.device == 1 && at.index == 3);
    env.at = nullptr;
    CHECK(!WaitButton(devs, 100, {}, env, at));
}

void Centre() {
    const std::string ini = "# mine\n[0483:a355]\nname = base\nsteer_axis = 0\n\n[046d:c24f]\nsteer_center = 5\n";
    CHECK(SetKey(ini, "0483:a355", "steer_center", "-120") ==
          "# mine\n[0483:a355]\nname = base\nsteer_axis = 0\nsteer_center = -120\n\n[046d:c24f]\nsteer_center = 5\n");
    CHECK(SetKey(ini, "046D:C24F", "steer_center", "9") ==
          "# mine\n[0483:a355]\nname = base\nsteer_axis = 0\n\n[046d:c24f]\nsteer_center = 9\n");
    CHECK(SetKey("", "0483:a355", "steer_center", "7") == "[0483:a355]\nsteer_center = 7\n");
    CHECK(SetKey("[x]\r\na = 1\r\n", "0483:a355", "steer_center", "7") == "[x]\na = 1\n\n[0483:a355]\nsteer_center = 7\n");
}

}  // namespace

int main() {
    Profile();
    Pedals();
    Setup();
    Centre();
    std::printf(g_failed ? "%d check(s) failed\n" : "all passed\n", g_failed);
    return g_failed ? 1 : 0;
}
