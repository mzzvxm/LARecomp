// Pedals, buttons and a shifter on their own devices (wheel_multi_core.h), with made-up devices: no SDL,
// DirectInput or game. Exit 0 = passed.

#include "wheel_file.h"
#include "wheel_multi_core.h"

#include <array>
#include <cmath>
#include <cstdio>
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

// Which axis of which device moved most.
void Moved() {
    Travels t(3);
    Control at;
    CHECK(Best(t, {}, kMoved, at) == Found::kNothing);
    t[1][1].delta = 40000;
    t[0][0].delta = 60000;
    CHECK(Best(t, {{0, 0}}, kMoved, at) == Found::kOne && at.device == 1 && at.index == 1);
    t[2][0].delta = 39000;
    CHECK(Best(t, {{0, 0}}, kMoved, at) == Found::kTwoAlike);

    // A device that had sent nothing: its axes jump to where they rest at its first report, and only the pressed
    // one has a range. A single axis that jumps in one step still counts.
    std::array<Travel, kAxes> axes;
    for (int a = 0; a < 3; ++a) axes[size_t(a)] = {0, -32768, 0, -32768, -32768};
    axes[1] = {0, 32767, 0, -32768, 32767};
    SetDeltas(axes, 3, true);
    CHECK(axes[0].delta == 0 && axes[1].delta == 65535 && axes[2].delta == 0);
    std::array<Travel, kAxes> one;
    one[0] = {0, 30000, 0, 30000, 30000};
    SetDeltas(one, 1, true);
    CHECK(one[0].delta == 30000);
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

// A save that cannot be written leaves the file and its copy as they were.
void Files() {
    namespace fs = std::filesystem;
    namespace file = larecomp::wheel::file;
    const fs::path dir = fs::temp_directory_path() / "larecomp_wheel_file_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path ini = dir / "p.ini";
    std::string text;
    CHECK(file::Read(ini, text) && text.empty());
    CHECK(file::Replace(ini, "", "one\n") && !fs::exists(dir / "p.ini.bak"));
    CHECK(file::Replace(ini, "one\n", "two\n") && file::Read(ini, text) && text == "two\n");
    CHECK(file::Read(dir / "p.ini.bak", text) && text == "one\n");
    fs::create_directories(dir / "p.ini.tmp");  // the new file cannot be made
    CHECK(!file::Replace(ini, "two\n", "three\n"));
    CHECK(file::Read(ini, text) && text == "two\n");
    CHECK(file::Read(dir / "p.ini.bak", text) && text == "two\n");  // the copy is of the file as it was read
    CHECK(!file::Read(dir, text));  // there, and not readable as a file
    // Only a part of the new text reached the disk, and no write failed: the old file stays.
    const auto half = [](const fs::path& next) { std::ofstream(next, std::ios::binary | std::ios::trunc) << "thr"; };
    fs::remove_all(dir / "p.ini.tmp");
    CHECK(!file::Put(ini, "three\n", half));
    CHECK(file::Read(ini, text) && text == "two\n" && !fs::exists(dir / "p.ini.tmp"));
    fs::remove_all(dir);
}

}  // namespace

void SameDevice() {
    const char* one = "\\\\?\\HID#VID_0EB7&PID_0020&COL01#9&C48D813&0&0000#{4D1E55B2}";
    const char* two = "\\\\?\\HID#VID_0EB7&PID_0020&COL02#9&C48D813&0&0001#{4D1E55B2}";
    const char* other = "\\\\?\\HID#VID_0EB7&PID_0020&COL01#9&1F00AA2&0&0000#{4D1E55B2}";
    const char* plain = "\\\\?\\HID#VID_0079&PID_0006#7&11AA&0&0000#{4D1E55B2}";
    const char* plain2 = "\\\\?\\HID#VID_0079&PID_0006#7&22BB&0&0000#{4D1E55B2}";
    CHECK(MaybeSameDevice(one, two) && MaybeSameDevice(one, one));
    CHECK(!MaybeSameDevice(one, other) && !MaybeSameDevice(two, other));
    CHECK(!MaybeSameDevice(plain, plain2));
    CHECK(MaybeSameDevice(nullptr, one));
    CHECK(!MaybeSameDevice("/dev/input/event5", "/dev/input/event6"));
    CHECK(MaybeSameDevice("/dev/input/event5", "/dev/input/event5"));
}

int main() {
    SameDevice();
    Profile();
    Pedals();
    Moved();
    Centre();
    Files();
    std::printf(g_failed ? "%d check(s) failed\n" : "all passed\n", g_failed);
    return g_failed ? 1 : 0;
}
