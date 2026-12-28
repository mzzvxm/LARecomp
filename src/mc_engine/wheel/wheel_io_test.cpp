// The wheel thread itself (wheel_input.cpp) with a fake wheel of two and three devices: SDL's virtual joysticks,
// and a made-up DirectInput reader for the fallback. It runs the setup as the window does, then drives with the
// saved profile, unplugs the pedals and plugs them in again. No wheel, window or game.
//
//   larecomp_wheel_io_test [folder to work in]        exit 0 = passed
//
// Without a folder it works in one of its own under the temporary folder: it writes and deletes
// wheel_profiles.ini there.
//
// Built with SDL_IsJoystickVirtual renamed to TestIsVirtual, so that the virtual joysticks count as real ones,
// and with io_test/ ahead of src/ on the include path for the stand-ins of the game's settings and log.

#include "settings/larecomp_settings.h"
#include "wheel_dinput.h"
#include "wheel_ffb.h"
#include "wheel_input.h"
#include "wheel_setup_view.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <string>
#include <thread>
#include <vector>

extern "C" bool SDLCALL TestIsVirtual(SDL_JoystickID) { return false; }

namespace {
std::mutex g_path_mutex;
std::map<SDL_JoystickID, std::string> g_path;  // virtual joysticks have none of their own
std::atomic<int> g_di_opens{0};
}  // namespace

extern "C" const char* SDLCALL TestPath(SDL_JoystickID id) {
    std::lock_guard<std::mutex> l(g_path_mutex);
    const auto it = g_path.find(id);
    return it == g_path.end() ? nullptr : it->second.c_str();
}

namespace {
std::mutex g_di_mutex;
std::map<uint32_t, std::vector<int>> g_di;  // vid:pid the fake DirectInput reads, and its axes
int g_failed = 0;
}  // namespace

namespace larecomp::cvar {
std::string GetFlagByName(std::string_view) { return "xinput"; }  // the exe's SDL is its own copy
bool SetFlagByName(std::string_view name, std::string_view value) {
    if (name == "wheel_learn") larecomp::settings::wheel_learn.Set(value == "true");
    if (name == "wheel_set_center") larecomp::settings::wheel_set_center.Set(value == "true");
    return true;
}
void RegisterChangeCallback(std::string_view, std::function<void(std::string_view, std::string_view)>) {}
}  // namespace larecomp::cvar

namespace larecomp::wheel::ffb {
std::atomic<int> g_opened{0}, g_released{0};
void GameStarted() {}
std::mutex g_steering_mutex;
std::string g_steering;  // the path force feedback was last told
void DeviceOpened(bool, uint16_t, uint16_t, const char* path) {
    std::lock_guard<std::mutex> l(g_steering_mutex);
    g_steering = path ? path : "";
    ++g_opened;
}
std::string Steering() {
    std::lock_guard<std::mutex> l(g_steering_mutex);
    return g_steering;
}
void DeviceClosing() {}
std::atomic<bool> g_heard{true}, g_moving{false};
void Tick(const TickIn& in) {
    g_heard = in.reading;
    g_moving = in.car_moving;
}
Report LastReport() { return Report::kCentringOnly; }
void NoteReleased() { ++g_released; }
}  // namespace larecomp::wheel::ffb

namespace larecomp::wheel::dinput {
struct Pad {
    uint32_t key;
};
static std::vector<int> Read(uint32_t key) {
    std::lock_guard<std::mutex> l(g_di_mutex);
    const auto it = g_di.find(key);
    return it == g_di.end() ? std::vector<int>{} : it->second;
}
// Listed when the made-up DirectInput has the ids at all; live once it sends something.
Pad* Open(uint16_t vid, uint16_t pid) {
    ++g_di_opens;
    const uint32_t key = uint32_t(vid) << 16 | pid;
    return Read(key).empty() ? nullptr : new Pad{key};
}
bool Live(const Pad* p) {
    for (int v : Read(p->key)) {
        if (v != 0) return true;
    }
    return false;
}
void Poll(Pad*) {}
int Axis(const Pad* p, int i) {
    const auto v = Read(p->key);
    return i >= 0 && i < int(v.size()) ? v[size_t(i)] : 0;
}
bool Button(const Pad*, int) { return false; }
int Hat(const Pad*, int) { return 0; }
void Close(Pad* p) { delete p; }
}  // namespace larecomp::wheel::dinput

namespace {

using namespace larecomp::wheel;
using setup::Step;

#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_failed;                                                \
        }                                                              \
    } while (0)

void Wait(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// Waits up to five seconds for something to become true on the wheel thread.
bool Until(const std::function<bool()>& what) {
    for (int i = 0; i < 500; ++i) {
        if (what()) return true;
        Wait(10);
    }
    return false;
}
bool OnStep(Step s) { return Until([s] { return ReadSetup().step == s; }); }

// The wheel thread may be reading the file, and Windows does not delete a file that is open: asked again until it goes,
// and never with the form that throws, which ends the program without a word.
void DropProfiles() {
    std::error_code ec;
    CHECK(Until([&ec] {
        std::filesystem::remove("wheel_profiles.ini", ec);
        return !ec;
    }));
}

struct Virtual {
    SDL_JoystickID id = 0;
    SDL_Joystick* js = nullptr;
    void Plug(uint16_t vid, uint16_t pid, const char* name, SDL_JoystickType type, int axes, int buttons,
              int hats = 0) {
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = uint16_t(type);
        desc.vendor_id = vid;
        desc.product_id = pid;
        desc.naxes = uint16_t(axes);
        desc.nbuttons = uint16_t(buttons);
        desc.nhats = uint16_t(hats);
        desc.name = name;
        id = SDL_AttachVirtualJoystick(&desc);
        js = SDL_OpenJoystick(id);
        CHECK(id != 0 && js);
    }
    void Unplug() {
        SDL_CloseJoystick(js);
        SDL_DetachVirtualJoystick(id);
        js = nullptr;
    }
    void Axis(int a, int v) { SDL_SetJoystickVirtualAxis(js, a, Sint16(v)); }
    void Button(int b, bool down) { SDL_SetJoystickVirtualButton(js, b, down); }
    void Hat(int bits) { SDL_SetJoystickVirtualHat(js, 0, Uint8(bits)); }
    void Dpad(int bits) {
        Wait(100);
        Hat(bits);
        Wait(150);
        Hat(SDL_HAT_CENTERED);
        Wait(100);
    }
    void Press(int b) {
        Wait(100);
        Button(b, true);
        Wait(150);
        Button(b, false);
        Wait(100);
    }
};

PadIn Drive() {
    PadIn pad;
    ApplyToState(pad, false);
    return pad;
}

std::string Ini() {
    std::ifstream in("wheel_profiles.ini");
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
bool Has(const std::string& text, const std::string& line) { return text.find(line + "\n") != std::string::npos; }

void Pedal(Virtual& on, int axis) {
    Wait(100);
    for (int v : {-16000, 0, 16000, 32767}) {
        on.Axis(axis, v);
        Wait(60);
    }
    Wait(200);
    on.Axis(axis, -32768);
}

// A base that only steers, a pedal set with a handbrake button, and a rim with the paddles.
void ThreeDevices() {
    Virtual base, pedals, rim;
    base.Plug(0x0483, 0xa355, "test base", SDL_JOYSTICK_TYPE_WHEEL, 2, 0);
    pedals.Plug(0x30b7, 0x1001, "test pedals", SDL_JOYSTICK_TYPE_UNKNOWN, 3, 4);
    rim.Plug(0x0483, 0x0100, "test rim", SDL_JOYSTICK_TYPE_UNKNOWN, 0, 16);
    for (int a = 0; a < 3; ++a) pedals.Axis(a, -32768);

    OpenSetup();
    CHECK(OnStep(Step::kCentre));
    CHECK(SetupIsOpen());
    CHECK(!Drive().rt);  // the wheel drives nothing while the window is open
    SendSetup(SetupCommand::kNext);
    CHECK(OnStep(Step::kLeft));
    Wait(100);
    base.Axis(0, -30000);
    CHECK(OnStep(Step::kRight));
    base.Axis(0, 30000);
    CHECK(OnStep(Step::kRotation));
    base.Axis(0, 0);
    SendSetup(SetupCommand::kRotation, 900);
    SendSetup(SetupCommand::kNext);
    CHECK(OnStep(Step::kThrottle));
    Pedal(pedals, 1);
    CHECK(OnStep(Step::kBrake));
    Pedal(pedals, 2);
    CHECK(OnStep(Step::kButton));
    rim.Press(4);
    rim.Press(5);
    pedals.Press(0);
    for (int i = 3; i < setup::kButtonCount; ++i) SendSetup(SetupCommand::kSkip);
    CHECK(OnStep(Step::kGear));
    SendSetup(SetupCommand::kSkip);
    CHECK(OnStep(Step::kDone));
    CHECK(Ini().empty());  // nothing is written before Save
    SendSetup(SetupCommand::kNext);
    CHECK(Until([] { return !SetupIsOpen(); }));
    const std::string ini = Ini();
    CHECK(Has(ini, "[0483:a355]") && Has(ini, "steer_axis = 0"));
    CHECK(Has(ini, "throttle_other = 30b7:1001 axis 1 rest -32768 full 32767"));
    CHECK(Has(ini, "brake_other = 30b7:1001 axis 2 rest -32768 full 32767"));
    CHECK(Has(ini, "button_other.0483:0100.4 = RB") && Has(ini, "button_other.0483:0100.5 = LB") &&
          Has(ini, "button_other.30b7:1001.0 = A"));

    // Driving with it.
    base.Axis(0, 16384);
    pedals.Axis(1, 32767);
    CHECK(Until([] { const PadIn p = Drive(); return p.rt == 255 && p.lt == 0 && p.lx > 16000; }));
    {
        // The steering is lifted over the game's dead zone only where the game takes one off.
        larecomp::settings::wheel_cancel_game_deadzone.Set(0.05);
        PadIn wheel_path, pad_path;
        wheel_path.game_reads_wheel = true;
        ApplyToState(wheel_path, false);
        ApplyToState(pad_path, false);
        CHECK(wheel_path.lx > 16000 && pad_path.lx - wheel_path.lx > 600);
        larecomp::settings::wheel_cancel_game_deadzone.Set(0.0);
    }
    rim.Button(4, true);
    CHECK(Until([] { return (Drive().buttons & 0x0200) != 0; }));  // RB
    rim.Button(4, false);
    // Unplugged with the accelerator down: released, the wheel still steers.
    pedals.Unplug();
    CHECK(Until([] { const PadIn p = Drive(); return p.rt == 0 && p.lt == 0 && p.lx > 16000; }));
    // Back: nothing until it reports, then as before.
    pedals.Plug(0x30b7, 0x1001, "test pedals", SDL_JOYSTICK_TYPE_UNKNOWN, 3, 4);
    Wait(1500);
    CHECK(Drive().rt == 0 && Drive().lt == 0);
    pedals.Axis(1, 32767);
    pedals.Axis(2, -32768);
    CHECK(Until([] { const PadIn p = Drive(); return p.rt == 255 && p.lt == 0; }));

    // The test page reads the same, and the game is driven by none of it.
    OpenSetup();
    CHECK(OnStep(Step::kStart));
    SendSetup(SetupCommand::kTest);
    pedals.Axis(2, 32767);
    CHECK(Until([] { const SetupView v = ReadSetup(); return v.test_ready && v.throttle > 0.99f && v.brake > 0.99f; }));
    CHECK(Drive().rt == 0);
    SendSetup(SetupCommand::kCancel);
    CHECK(Until([] { return !SetupIsOpen(); }));
    CHECK(Ini() == ini);
    base.Unplug();
    pedals.Unplug();
    rim.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));

    // Plugged back in and turned: it has come into use once more, which the game is told.
    const uint32_t before = WheelArrivals();
    CHECK(before > 0);
    base.Plug(0x0483, 0xa355, "test base", SDL_JOYSTICK_TYPE_WHEEL, 2, 0);
    base.Axis(0, 8000);
    Wait(3500);
    base.Axis(0, 20000);
    CHECK(Until([before] { return WheelPresent() && WheelArrivals() == before + 1; }));
    base.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));
}

// One device made by a mapping tool: no known type, eight axes, pedals resting at the top of their range or in the
// middle. It is set up alone, then used although a wheel nobody set up is listed too, even when it appears last.
void MappedDevice() {
    DropProfiles();
    Virtual mapped;
    mapped.Plug(0x1234, 0xbead, "test mapped device", SDL_JOYSTICK_TYPE_UNKNOWN, 8, 32);
    mapped.Axis(1, 32767);
    Wait(1200);
    CHECK(!WheelPresent());  // not a wheel until the setup says so

    OpenSetup();
    CHECK(OnStep(Step::kCentre));
    SendSetup(SetupCommand::kNext);
    CHECK(OnStep(Step::kLeft));
    Wait(100);
    mapped.Axis(0, -30000);
    CHECK(OnStep(Step::kRight));
    mapped.Axis(0, 30000);
    CHECK(OnStep(Step::kRotation));
    mapped.Axis(0, 0);
    SendSetup(SetupCommand::kSkip);
    CHECK(OnStep(Step::kThrottle));
    Wait(100);
    for (int v : {16000, 0, -16000, -32768}) {  // rests at the top, pressed goes down
        mapped.Axis(1, v);
        Wait(60);
    }
    Wait(200);
    mapped.Axis(1, 32767);
    CHECK(OnStep(Step::kBrake));
    Wait(100);
    for (int v : {10000, 20000, 32767}) {  // rests in the middle, has never moved
        mapped.Axis(2, v);
        Wait(60);
    }
    Wait(200);
    mapped.Axis(2, 0);
    CHECK(OnStep(Step::kButton));
    for (int i = 0; i < setup::kButtonCount; ++i) SendSetup(SetupCommand::kSkip);
    CHECK(OnStep(Step::kGear));
    SendSetup(SetupCommand::kSkip);
    CHECK(OnStep(Step::kDone));
    SendSetup(SetupCommand::kNext);
    CHECK(Until([] { return !SetupIsOpen(); }));
    const std::string ini = Ini();
    CHECK(Has(ini, "[1234:bead]") && Has(ini, "throttle_rest = 32767") && Has(ini, "throttle_full = -32768"));
    CHECK(Has(ini, "brake_rest = 0") && Has(ini, "brake_full = 32767"));
    mapped.Axis(1, -32768);
    CHECK(Until([] { const PadIn p = Drive(); return p.rt == 255 && p.lt == 0; }));
    mapped.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));

    Virtual other;
    other.Plug(0x0483, 0x0200, "test other wheel", SDL_JOYSTICK_TYPE_WHEEL, 4, 8);
    CHECK(Until([] { return WheelPresent(); }));
    mapped.Plug(0x1234, 0xbead, "test mapped device", SDL_JOYSTICK_TYPE_UNKNOWN, 8, 32);
    Wait(1500);
    mapped.Axis(1, -32768);
    CHECK(Until([] { return Drive().rt == 255; }));
    mapped.Unplug();
    other.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));
}

// One axis for both pedals, going either way for the accelerator, set up with nothing but the wheel: its buttons
// are Next and Save and D-pad down is Skip. A Save that cannot write keeps the window.
void CombinedByTheWheelsButtons(int gas) {
    DropProfiles();
    Virtual w;
    w.Plug(0x0483, 0x0300, "test combined wheel", SDL_JOYSTICK_TYPE_WHEEL, 2, 8, 1);
    Wait(1200);
    OpenSetup();
    CHECK(OnStep(Step::kCentre));
    Wait(200);
    w.Press(0);
    CHECK(OnStep(Step::kLeft));
    Wait(100);
    w.Axis(0, -30000);
    CHECK(OnStep(Step::kRight));
    w.Axis(0, 30000);
    CHECK(OnStep(Step::kRotation));
    w.Axis(0, 0);
    w.Press(0);
    CHECK(OnStep(Step::kThrottle));
    for (const int way : {gas, -gas}) {
        Wait(200);
        for (int k = 1; k <= 4; ++k) {
            w.Axis(1, way * k / 4);
            Wait(60);
        }
        Wait(200);
        w.Axis(1, 0);
        CHECK(OnStep(way == gas ? Step::kBrake : Step::kButton));
    }
    auto skip = [&w] { w.Dpad(SDL_HAT_DOWN); };
    CHECK(OnStep(Step::kButton));
    for (int i = 0; i < setup::kButtonCount; ++i) {
        if (i == 2) {
            Wait(150);
            w.Press(2);  // A
        } else if (i == 8) {
            Wait(150);
            w.Press(6);  // L3, on a spare button
        } else {
            skip();
        }
    }
    CHECK(OnStep(Step::kGear));
    skip();  // no shifter
    CHECK(OnStep(Step::kDone));
    std::filesystem::create_directories("wheel_profiles.ini.tmp");
    Wait(150);
    w.Press(0);
    Wait(300);
    CHECK(SetupIsOpen() && ReadSetup().step == Step::kDone && !ReadSetup().note.empty() && Ini().empty());
    std::filesystem::remove("wheel_profiles.ini.tmp");
    w.Press(0);
    CHECK(Until([] { return !SetupIsOpen(); }));
    // The test page says what force feedback did, and the spare button reads as what it was set to.
    OpenSetup();
    CHECK(OnStep(Step::kStart));
    SendSetup(SetupCommand::kTest);
    CHECK(OnStep(Step::kTest));
    w.Button(6, true);
    CHECK(Until([] { return ReadSetup().test_buttons == "L3"; }));
    CHECK(ReadSetup().ffb == ffb::ReportText(ffb::Report::kCentringOnly, true));
    w.Button(6, false);
    SendSetup(SetupCommand::kCancel);
    CHECK(Until([] { return !SetupIsOpen(); }));
    // What force feedback is told before it may nudge: whether the car moves, and whether the wheel is heard at all.
    CHECK(Until([] { NoteHudGear(2, 12.0f, 12.0f); return ffb::g_moving.load(); }));
    Wait(1000);
    CHECK(ffb::g_moving.load());  // a hitch in the HUD does not make the car stand
    CHECK(Until([] { NoteHudGear(1, 0.0f, 0.0f); return !ffb::g_moving.load(); }));
    for (int a = 0; a < 4; ++a) w.Axis(a, 0);  // nothing but exact zeros: a wheel nobody hears, so no nudge
    CHECK(Until([] { return !ffb::g_heard.load(); }));
    // Silent for longer: the force-feedback handle is let go in case it is the cause, and closing the setup opens it again.
    CHECK(Until([] { return ffb::g_released.load() > 0; }));
    w.Axis(1, -gas);
    CHECK(Until([] { return ffb::g_heard.load(); }));
    const int opened = ffb::g_opened.load();
    OpenSetup();
    CHECK(OnStep(Step::kStart));
    SendSetup(SetupCommand::kCancel);
    CHECK(Until([] { return !SetupIsOpen(); }));
    CHECK(Until([&] { return ffb::g_opened.load() > opened; }));
    larecomp::settings::wheel_mode.Set("wheel");
    Wait(1500);
    w.Axis(1, gas);
    CHECK(Until([] { const PadIn p = Drive(); return p.rt == 255 && p.lt == 0; }));
    w.Axis(1, -gas);
    CHECK(Until([] { const PadIn p = Drive(); return p.rt == 0 && p.lt == 255; }));
    w.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));
}

// The question at start: the D-pad answers it, once the window says it is on screen.
void Question() {
    DropProfiles();
    Virtual w;
    w.Plug(0x0483, 0x0400, "test asked wheel", SDL_JOYSTICK_TYPE_WHEEL, 2, 8, 1);
    Wait(1200);
    OpenSetup(true);
    CHECK(OnStep(Step::kAsk));
    Wait(200);
    w.Dpad(SDL_HAT_UP);  // nothing has been drawn
    CHECK(ReadSetup().step == Step::kAsk);
    SendSetup(SetupCommand::kDrawn);
    Wait(200);
    w.Press(0);
    CHECK(ReadSetup().step == Step::kAsk);
    w.Dpad(SDL_HAT_UP);
    CHECK(OnStep(Step::kCentre));
    SendSetup(SetupCommand::kCancel);
    CHECK(Until([] { return !SetupIsOpen(); }));
    CHECK(Ini().empty());
    w.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));
}

// Two devices that SDL reads nothing from and DirectInput does.
// The number of axes of the wheel opened last, as the report has it.
int OpenedAxes() {
    std::ifstream in("wheel_report.txt");
    const std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const size_t at = all.rfind("\naxes ");
    return at == std::string::npos ? -1 : std::atoi(all.c_str() + at + 6);
}

// A wheel base listed twice with the same ids, one of the two fed, and nothing but exact zeros while it is held
// straight. The two need not be alike (a Fanatec's dead one has more axes and hats); the dead one is listed first.
struct Twins {
    Virtual dead, fed;
    void Plug(uint16_t pid) {
        dead.Plug(0x0eb7, pid, "test twin base", SDL_JOYSTICK_TYPE_WHEEL, 12, 32, 4);
        fed.Plug(0x0eb7, pid, "test twin base", SDL_JOYSTICK_TYPE_WHEEL, 8, 32, 1);
    }
    void Unplug() {
        fed.Unplug();
        dead.Unplug();
        CHECK(Until([] { return !WheelPresent(); }));
    }
};

void ListedTwice() {
    // In the game, with the pedals on their own plug: a base like this may rightly read all zero, so nothing but the
    // twin sending says which one to read.
    std::ofstream("wheel_profiles.ini") << "[0eb7:0022]\nsteer_axis = 0\n"
                                           "throttle_other = 0eb7:1839 axis 0 rest -32768 full 32767\n";
    larecomp::settings::wheel_mode.Set("wheel");
    {
        Twins t;
        t.Plug(0x0022);
        Wait(3500);
        CHECK(OpenedAxes() == 12);  // nothing said which: the first
        t.fed.Axis(0, 20000);
        CHECK(Until([] { return Drive().lx > 11000; }));
        CHECK(OpenedAxes() == 8);
        t.Unplug();
    }
    // The setup.
    std::ofstream("wheel_profiles.ini").close();
    {
        Twins t;
        t.Plug(0x0020);
        Wait(1500);
        OpenSetup();
        CHECK(OnStep(Step::kCentre));
        Wait(300);
        SendSetup(SetupCommand::kNext);
        CHECK(OnStep(Step::kLeft));
        Wait(2500);  // long past any look at which of the two is alive
        t.fed.Axis(0, -32000);
        CHECK(OnStep(Step::kRight));
        t.fed.Axis(0, 32000);
        CHECK(OnStep(Step::kRotation));
        t.fed.Axis(0, 0);
        SendSetup(SetupCommand::kCancel);
        CHECK(Until([] { return !SetupIsOpen(); }));
        t.Unplug();
    }
    // Once heard, it is the one opened for the rest of the run, before it says anything again.
    std::ofstream("wheel_profiles.ini") << "[0eb7:0020]\nsteer_axis = 0\n";
    {
        Twins t;
        t.Plug(0x0020);
        CHECK(Until([] { return OpenedAxes() == 8; }));
        Wait(1500);
        CHECK(OpenedAxes() == 8);
        t.fed.Axis(0, 20000);
        CHECK(Until([] { return Drive().lx > 11000; }));
        t.Unplug();
    }
}

// A base SDL is never fed and DirectInput is, held straight when first looked at: it reads exactly zero there too.
void SilentUntilTurned() {
    std::ofstream("wheel_profiles.ini").close();
    {
        std::lock_guard<std::mutex> l(g_di_mutex);
        g_di[0x11110003] = {0, 0};
    }
    Virtual base;
    base.Plug(0x1111, 0x0003, "quiet base", SDL_JOYSTICK_TYPE_WHEEL, 2, 13, 1);
    Wait(1500);
    OpenSetup();
    CHECK(OnStep(Step::kCentre));
    Wait(300);
    SendSetup(SetupCommand::kNext);
    CHECK(OnStep(Step::kLeft));
    Wait(2800);  // past the first try of DirectInput, which finds only zeros
    const auto turn = [](int v) {
        std::lock_guard<std::mutex> l(g_di_mutex);
        g_di[0x11110003] = {v, 0};
    };
    turn(-32000);
    CHECK(OnStep(Step::kRight));
    turn(32000);
    CHECK(OnStep(Step::kRotation));
    turn(0);
    SendSetup(SetupCommand::kCancel);
    CHECK(Until([] { return !SetupIsOpen(); }));
    base.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));

    // The same in the game.
    std::ofstream("wheel_profiles.ini") << "[1111:0003]\nsteer_axis = 0\n";
    larecomp::settings::wheel_mode.Set("wheel");
    Virtual again;
    again.Plug(0x1111, 0x0003, "quiet base", SDL_JOYSTICK_TYPE_WHEEL, 2, 13, 1);
    Wait(3500);
    turn(20000);
    CHECK(Until([] { return Drive().lx > 11000; }));
    again.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));
    std::lock_guard<std::mutex> l(g_di_mutex);
    g_di.erase(0x11110003);
}

// A brake that rests an eighth off where the setup read it must not hold the car's brake on, and still reaches full.
void BrakeThatRestsOff() {
    std::ofstream("wheel_profiles.ini") << "[1111:0006]\nsteer_axis = 0\nthrottle_axis = 1\nbrake_axis = 2\n"
                                           "throttle_rest = -32768\nbrake_rest = -32768\n";
    larecomp::settings::wheel_mode.Set("wheel");
    larecomp::settings::wheel_cancel_game_deadzone.Set(0.05);
    Virtual w;
    w.Plug(0x1111, 0x0006, "off pedal", SDL_JOYSTICK_TYPE_WHEEL, 3, 13, 1);
    w.Axis(1, -32768);
    w.Axis(2, -24576);
    CHECK(Until([] { return WheelPresent(); }));
    Wait(600);
    CHECK(Drive().lt == 0 && Drive().rt == 0);
    w.Axis(2, 32767);
    CHECK(Until([] { return Drive().lt == 255; }));
    w.Axis(2, -24576);
    CHECK(Until([] { return Drive().lt == 0; }));
    w.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));
    larecomp::settings::wheel_cancel_game_deadzone.Set(0.0);
}

// A wheel that sends nothing until it is first touched, at a start where nobody touches it: every axis and button
// reads 0, also while the game looks for its controllers. It is left out until it sends, and then the game is told to
// look again and force feedback is opened again. A wheel that falls silent a second time keeps it closed.
void UntouchedAtStart() {
    std::ofstream("wheel_profiles.ini") << "[1111:0005]\nsteer_axis = 0\n";
    larecomp::settings::wheel_mode.Set("wheel");
    const int opened = ffb::g_opened.load(), released = ffb::g_released.load();
    Virtual w;
    w.Plug(0x1111, 0x0005, "untouched wheel", SDL_JOYSTICK_TYPE_WHEEL, 4, 13, 1);
    CHECK(Until([&] { return ffb::g_released.load() == released + 1; }));
    CHECK(!WheelPresent() && ffb::g_opened.load() == opened + 1);
    const uint32_t looks = WheelArrivals();
    w.Axis(0, 9000);
    CHECK(Until([] { return WheelPresent(); }));
    CHECK(Until([&] { return ffb::g_opened.load() == opened + 2; }));
    CHECK(WheelArrivals() > looks);
    w.Axis(0, 0);
    CHECK(Until([&] { return ffb::g_released.load() == released + 2; }));
    w.Axis(0, 9000);
    CHECK(Until([] { return WheelPresent(); }));
    Wait(1500);
    CHECK(ffb::g_opened.load() == opened + 2);
    w.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));
}

// A path as Windows names one collection of a HID device.
void Path(SDL_JoystickID id, const char* instance, int collection) {
    char b[160];
    std::snprintf(b, sizeof b, "\\\\?\\HID#VID_0EB7&PID_0030&COL0%d#%s&0&000%d#{4d1e55b2}", collection, instance, collection - 1);
    std::lock_guard<std::mutex> l(g_path_mutex);
    g_path[id] = b;
}

// Two equal devices are two: what the second one sends is not taken for the first. One device's two collections are one.
void EqualDevices() {
    std::ofstream("wheel_profiles.ini") << "[0eb7:0030]\nsteer_axis = 0\n"
                                           "throttle_other = 0eb7:1839 axis 0 rest -32768 full 32767\n";
    larecomp::settings::wheel_mode.Set("wheel");
    for (const bool one : {false, true}) {
        Virtual first, second;
        first.Plug(0x0eb7, 0x0030, "equal thing", SDL_JOYSTICK_TYPE_WHEEL, 4, 13, 1);
        second.Plug(0x0eb7, 0x0030, "equal thing", SDL_JOYSTICK_TYPE_WHEEL, 4, 13, 1);
        Path(first.id, "9&aaaa", 1);
        Path(second.id, one ? "9&aaaa" : "9&bbbb", one ? 2 : 1);
        Wait(3000);
        second.Axis(0, 20000);
        if (one) {
            CHECK(Until([] { return Drive().lx > 11000; }));
            // Force feedback is told the entry that sends.
            CHECK(Until([&] { return ffb::Steering() == TestPath(second.id); }));
        } else {
            Wait(1500);
            CHECK(Drive().lx < 3000);
        }
        second.Unplug();
        first.Unplug();
        CHECK(Until([] { return !WheelPresent(); }));
    }
}

// DirectInput is opened by the ids alone, so with two equal devices it may be reading the other one: the first stays
// on SDL, whether the second was there from the start or was plugged in after DirectInput was opened.
void EqualThroughDirectInput() {
    std::ofstream("wheel_profiles.ini") << "[0eb7:0030]\nsteer_axis = 0\n";
    larecomp::settings::wheel_mode.Set("wheel");
    const auto di = [](int v) {
        std::lock_guard<std::mutex> l(g_di_mutex);
        g_di[0x0eb70030] = {v, 0};
    };
    for (const bool later : {false, true}) {
        di(0);
        const int before = g_di_opens;
        Virtual first, second;
        first.Plug(0x0eb7, 0x0030, "equal thing", SDL_JOYSTICK_TYPE_WHEEL, 4, 13, 1);
        Path(first.id, "9&aaaa", 1);
        if (later) Wait(3000);
        second.Plug(0x0eb7, 0x0030, "equal thing", SDL_JOYSTICK_TYPE_WHEEL, 4, 13, 1);
        Path(second.id, "9&bbbb", 1);
        Wait(later ? 500 : 3000);
        second.Axis(0, 20000);
        di(20000);
        Wait(1500);
        CHECK(Drive().lx < 3000);
        CHECK(later ? g_di_opens - before > 0 : g_di_opens == before);
        di(0);
        second.Unplug();
        first.Unplug();
        CHECK(Until([] { return !WheelPresent(); }));
    }
    std::lock_guard<std::mutex> l(g_di_mutex);
    g_di.erase(0x0eb70030);
}

// DirectInput sees a movement a moment before SDL does, and SDL sends nothing for a while, twice over (an H-shifter
// in neutral, an idle button box): the wheel stays on SDL, and DirectInput is opened once.
void StaysOnSdl() {
    std::ofstream("wheel_profiles.ini") << "[1111:0004]\nsteer_axis = 0\n";
    larecomp::settings::wheel_mode.Set("wheel");
    const auto di = [](int v) {
        std::lock_guard<std::mutex> l(g_di_mutex);
        g_di[0x11110004] = {v, 0};
    };
    di(0);
    const int before = g_di_opens;
    Virtual base;
    base.Plug(0x1111, 0x0004, "working base", SDL_JOYSTICK_TYPE_WHEEL, 2, 13, 1);
    for (const int v : {9000, -9000}) {  // two quiet spells, SDL alone moving after each
        base.Axis(0, 0);
        Wait(3000);
        base.Axis(0, v);
        CHECK(Until([v] { return v > 0 ? Drive().lx > 3000 : Drive().lx < -3000; }));
    }
    CHECK(g_di_opens - before == 1);
    for (const int v : {20000, -20000}) {
        base.Axis(0, 0);
        di(0);
        Wait(3000);
        di(v);
        Wait(30);  // DirectInput first, as when the movement lands between the two reads
        base.Axis(0, v);
        CHECK(Until([v] { return v > 0 ? Drive().lx > 11000 : Drive().lx < -11000; }));
    }
    di(0);
    base.Axis(0, 9000);  // SDL alone moves: still the one read
    CHECK(Until([] { const int x = Drive().lx; return x > 3000 && x < 20000; }));
    CHECK(g_di_opens - before == 1);
    base.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));
    std::lock_guard<std::mutex> l(g_di_mutex);
    g_di.erase(0x11110004);
}

void ThroughDirectInput() {
    std::ofstream("wheel_profiles.ini") << "[1111:0001]\nsteer_axis = 0\n"
                                           "throttle_other = 1111:0002 axis 0 rest -32768 full 32767\n";
    {
        std::lock_guard<std::mutex> l(g_di_mutex);
        g_di[0x11110001] = {12000, 0};
        g_di[0x11110002] = {32767};
    }
    Virtual base, pedals;
    base.Plug(0x1111, 0x0001, "silent base", SDL_JOYSTICK_TYPE_WHEEL, 2, 0);
    pedals.Plug(0x1111, 0x0002, "silent pedals", SDL_JOYSTICK_TYPE_UNKNOWN, 1, 0);
    larecomp::settings::wheel_mode.Set("wheel");
    CHECK(Until([] { const PadIn p = Drive(); return p.lx > 11000 && p.rt == 255; }));
    pedals.Unplug();
    CHECK(Until([] { return Drive().rt == 0; }));
    base.Unplug();
}

// The shifter's R, on a manual car: standing, the gas goes to the game's brake input, which is what drives it backwards.
void LeverInR(Virtual& wheel, Virtual& shifter) {
    larecomp::settings::wheel_mode.Set("wheel");
    const auto drive = [](int gear, float forward) {
        NoteHudGear(gear, std::fabs(forward), forward);
        PadIn pad;
        ApplyToState(pad, true);
        return pad;
    };
    wheel.Axis(2, -32768);
    wheel.Axis(1, 32767);  // gas down
    CHECK(Until([&] { return drive(1, 0.0f).rt == 255; }));
    shifter.Button(7, true);
    CHECK(Until([&] { return drive(1, 0.0f).lt == 255 && drive(1, 0.0f).rt == 0; }));
    CHECK(drive(1, -5.0f).lt == 255 && drive(1, -5.0f).rt == 0);
    wheel.Axis(1, -32768);
    wheel.Axis(2, 32767);  // brake down, while backing
    CHECK(Until([&] { return drive(1, -5.0f).rt == 255 && drive(1, -5.0f).lt == 0; }));
    CHECK(drive(-1, 0.0f).rt == 0 && drive(-1, 0.0f).lt == 0);
    wheel.Axis(2, -32768);
    wheel.Axis(1, 32767);
    shifter.Button(7, false);
    CHECK(Until([&] { return drive(1, -2.0f).rt == 255 && drive(1, -2.0f).lt == 0; }));
    wheel.Axis(1, -32768);
    wheel.Axis(2, 32767);  // the brake, the lever in 1st or nowhere and the car still backing: it goes on braking
    CHECK(Until([&] { return drive(1, -2.0f).rt == 255 && drive(1, -2.0f).lt == 0; }));
    CHECK(drive(-1, 0.0f).rt == 0 && drive(-1, 0.0f).lt == 0);  // stopped: not away backwards again
    wheel.Axis(2, -32768);
    Wait(200);  // long enough for the release to be read: it gives nothing either way
    CHECK(drive(1, 0.0f).lt == 0);
    wheel.Axis(2, 32767);
    CHECK(Until([&] { return drive(1, 0.0f).lt == 255; }));
    wheel.Axis(2, -32768);
    larecomp::settings::wheel_mode.Set("auto");
}

// A pedal set on its own plug reads nothing until it is first touched. That is not where its brake rests.
void OtherBrakeThatRestsOff() {
    std::ofstream("wheel_profiles.ini") << "[1111:0007]\nsteer_axis = 0\n"
                                           "brake_other = 1111:0008 axis 1 rest -32768 full 32767\n";
    larecomp::settings::wheel_mode.Set("wheel");
    larecomp::settings::wheel_cancel_game_deadzone.Set(0.05);
    Virtual w, pedals;
    pedals.Plug(0x1111, 0x0008, "off pedals", SDL_JOYSTICK_TYPE_UNKNOWN, 3, 0);
    w.Plug(0x1111, 0x0007, "off base", SDL_JOYSTICK_TYPE_WHEEL, 3, 13, 1);
    w.Axis(0, 100);
    CHECK(Until([] { return WheelPresent(); }));
    Wait(600);
    CHECK(Drive().lt == 0);
    pedals.Axis(1, -24576);
    Wait(300);
    CHECK(Drive().lt == 0);
    pedals.Axis(1, 32767);
    CHECK(Until([] { return Drive().lt == 255; }));
    w.Unplug();
    pedals.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));
    larecomp::settings::wheel_cancel_game_deadzone.Set(0.0);
}

// A shifter with its own USB plug that SDL calls nothing in particular and that has buttons only, beside a wheel.
// The file also holds a section someone wrote by hand for the shifter alone, gears and no steering.
void ShifterOfItsOwn() {
    const std::string by_hand = "[044f:b660]\ngear.1 = 0\ngear.2 = 1\ngear.r = 7\n";
    std::ofstream("wheel_profiles.ini") << by_hand + "\n[044f:b66e]\nsteer_axis = 0\nthrottle_axis = 1\n"
                                                      "brake_axis = 2\nthrottle_rest = -32768\nbrake_rest = -32768\n";
    Virtual wheel, shifter;
    shifter.Plug(0x044f, 0xb660, "test shifter", SDL_JOYSTICK_TYPE_UNKNOWN, 0, 8);
    Wait(1200);
    CHECK(!WheelPresent());  // its section does not make it the wheel
    wheel.Plug(0x044f, 0xb66e, "test base", SDL_JOYSTICK_TYPE_WHEEL, 4, 13, 1);
    Wait(1500);
    NoteTransmission(false);

    OpenSetup();
    CHECK(OnStep(Step::kStart));
    SendSetup(SetupCommand::kButtons);
    CHECK(OnStep(Step::kButton));
    CHECK(ReadSetup().wheel == "test base");
    for (int i = 0; i < setup::kButtonCount; ++i) wheel.Dpad(SDL_HAT_DOWN);
    CHECK(OnStep(Step::kGear));
    CHECK(ReadSetup().shifter.empty());  // the lever has not moved yet
    shifter.Press(0);                    // 1st
    CHECK(Until([] { return !ReadSetup().shifter.empty(); }));
    wheel.Dpad(SDL_HAT_DOWN);  // no more forward gears
    shifter.Press(7);          // reverse
    CHECK(OnStep(Step::kDone));
    wheel.Press(0);
    CHECK(Until([] { return !SetupIsOpen(); }));
    const std::string ini = Ini();
    CHECK(Has(ini, "gear_other.1 = 044f:b660 0") && Has(ini, "gear_other.r = 044f:b660 7"));
    CHECK(Has(ini, "gear.2 = 1"));  // the hand-written section is left as it is

    Wait(1500);
    OpenSetup();
    CHECK(OnStep(Step::kStart));
    SendSetup(SetupCommand::kTest);
    CHECK(OnStep(Step::kTest));
    CHECK(ReadSetup().shifter.empty());
    shifter.Button(0, true);
    CHECK(Until([] { return ReadSetup().test_buttons == "gear 1" && !ReadSetup().shifter.empty(); }));
    NoteTransmission(true);
    CHECK(Until([] { return ReadSetup().shifter.empty(); }));
    shifter.Button(0, false);
    SendSetup(SetupCommand::kCancel);
    CHECK(Until([] { return !SetupIsOpen(); }));
    LeverInR(wheel, shifter);
    shifter.Unplug();
    wheel.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));
}

// A G27's H-shifter is buttons 8 to 13 (first to sixth) and 14 (reverse), all on the wheel itself. A profile
// that names them as gears and has no Start or Back lines must read only the gear, in the game and on the
// setup's test page.
void G27ShifterGears() {
    DropProfiles();
    std::ofstream("wheel_profiles.ini") << "[046d:c29b]\n"
                                           "steer_axis = 0\n"
                                           "gear.1 = 8\n"
                                           "gear.2 = 9\n"
                                           "gear.3 = 10\n"
                                           "gear.4 = 11\n"
                                           "gear.5 = 12\n"
                                           "gear.6 = 13\n"
                                           "gear.r = 14\n";
    larecomp::settings::wheel_mode.Set("wheel");
    Virtual w;
    w.Plug(0x046d, 0xc29b, "test G27", SDL_JOYSTICK_TYPE_WHEEL, 4, 15, 1);
    w.Axis(0, 1200);
    CHECK(Until([] { return WheelPresent(); }));
    Wait(300);
    for (int b = 8; b <= 14; ++b) {
        Wait(80);
        w.Button(b, true);
        Wait(150);
        CHECK(Drive().buttons == 0);  // no Back (0x20) or Start (0x10) from the generic layout
        w.Button(b, false);
        Wait(80);
    }

    OpenSetup();
    CHECK(OnStep(Step::kStart));
    SendSetup(SetupCommand::kTest);
    CHECK(OnStep(Step::kTest));
    static const char* const expected[] = {"gear 1", "gear 2", "gear 3", "gear 4", "gear 5", "gear 6", "gear R"};
    for (int b = 8; b <= 14; ++b) {
        Wait(100);
        w.Button(b, true);
        CHECK(Until([&] { return ReadSetup().test_buttons == expected[b - 8]; }));
        w.Button(b, false);
        CHECK(Until([] { return ReadSetup().test_buttons.empty(); }));
    }
    SendSetup(SetupCommand::kCancel);
    CHECK(Until([] { return !SetupIsOpen(); }));
    w.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));
    larecomp::settings::wheel_mode.Set("auto");
}

// A button.N line the player wrote themselves keeps its meaning even when the same button is a gear,
// in the wheel's own section and in [default].
void PlayerButtonLinesStay() {
    DropProfiles();
    std::ofstream("wheel_profiles.ini") << "[046d:c29b]\n"
                                           "steer_axis = 0\n"
                                           "button.8 = BACK\n"
                                           "gear.1 = 8\n";
    larecomp::settings::wheel_mode.Set("wheel");
    Virtual w;
    w.Plug(0x046d, 0xc29b, "test G27", SDL_JOYSTICK_TYPE_WHEEL, 4, 15, 1);
    w.Axis(0, 1200);
    CHECK(Until([] { return WheelPresent(); }));
    Wait(300);
    Wait(80);
    w.Button(8, true);
    CHECK(Until([] { return (Drive().buttons & 0x0020) != 0; }));  // Back
    w.Button(8, false);
    CHECK(Until([] { return Drive().buttons == 0; }));

    OpenSetup();
    CHECK(OnStep(Step::kStart));
    SendSetup(SetupCommand::kTest);
    CHECK(OnStep(Step::kTest));
    Wait(100);
    w.Button(8, true);
    CHECK(Until([] { return ReadSetup().test_buttons == "Back, gear 1"; }));
    w.Button(8, false);
    CHECK(Until([] { return ReadSetup().test_buttons.empty(); }));
    SendSetup(SetupCommand::kCancel);
    CHECK(Until([] { return !SetupIsOpen(); }));
    w.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));

    DropProfiles();
    std::ofstream("wheel_profiles.ini") << "[default]\n"
                                           "button.9 = START\n\n"
                                           "[046d:c29b]\n"
                                           "steer_axis = 0\n"
                                           "gear.2 = 9\n";
    Virtual again;
    again.Plug(0x046d, 0xc29b, "test G27", SDL_JOYSTICK_TYPE_WHEEL, 4, 15, 1);
    again.Axis(0, 1200);
    CHECK(Until([] { return WheelPresent(); }));
    Wait(300);
    Wait(80);
    again.Button(9, true);
    CHECK(Until([] { return (Drive().buttons & 0x0010) != 0; }));  // Start
    again.Button(9, false);
    CHECK(Until([] { return Drive().buttons == 0; }));
    again.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));
    larecomp::settings::wheel_mode.Set("auto");
}

// The standard A, B, X, Y, RB and LB give way to gears on their buttons too, not only Back and Start.
void GearOnStandardButtons() {
    DropProfiles();
    std::ofstream("wheel_profiles.ini") << "[046d:c29b]\n"
                                           "steer_axis = 0\n"
                                           "gear.1 = 0\n"
                                           "gear.2 = 1\n"
                                           "gear.3 = 2\n"
                                           "gear.4 = 3\n"
                                           "gear.5 = 4\n"
                                           "gear.6 = 5\n";
    larecomp::settings::wheel_mode.Set("wheel");
    Virtual w;
    w.Plug(0x046d, 0xc29b, "test wheel", SDL_JOYSTICK_TYPE_WHEEL, 4, 15, 1);
    w.Axis(0, 1200);
    CHECK(Until([] { return WheelPresent(); }));
    Wait(300);
    for (int b = 0; b < 6; ++b) {
        Wait(80);
        w.Button(b, true);
        Wait(150);
        CHECK(Drive().buttons == 0);  // none of A, B, X, Y, LB or RB
        w.Button(b, false);
        Wait(80);
    }
    w.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));
    larecomp::settings::wheel_mode.Set("auto");
}

// A wheel with no shifter at all keeps the generic Back on button 8 and Start on button 9.
void NoShifterKeepsBackStart() {
    DropProfiles();
    std::ofstream("wheel_profiles.ini") << "[046d:c24f]\n"
                                           "steer_axis = 0\n";
    larecomp::settings::wheel_mode.Set("wheel");
    Virtual w;
    w.Plug(0x046d, 0xc24f, "test G29", SDL_JOYSTICK_TYPE_WHEEL, 4, 15, 1);
    w.Axis(0, 1200);
    CHECK(Until([] { return WheelPresent(); }));
    Wait(300);
    Wait(80);
    w.Button(8, true);
    CHECK(Until([] { return (Drive().buttons & 0x0020) != 0; }));  // Back
    w.Button(8, false);
    CHECK(Until([] { return Drive().buttons == 0; }));
    w.Button(9, true);
    CHECK(Until([] { return (Drive().buttons & 0x0010) != 0; }));  // Start
    w.Button(9, false);
    CHECK(Until([] { return Drive().buttons == 0; }));

    OpenSetup();
    CHECK(OnStep(Step::kStart));
    SendSetup(SetupCommand::kTest);
    CHECK(OnStep(Step::kTest));
    Wait(100);
    w.Button(8, true);
    CHECK(Until([] { return ReadSetup().test_buttons == "Back"; }));
    w.Button(8, false);
    CHECK(Until([] { return ReadSetup().test_buttons.empty(); }));
    w.Button(9, true);
    CHECK(Until([] { return ReadSetup().test_buttons == "Start"; }));
    w.Button(9, false);
    CHECK(Until([] { return ReadSetup().test_buttons.empty(); }));
    SendSetup(SetupCommand::kCancel);
    CHECK(Until([] { return !SetupIsOpen(); }));
    w.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));
    larecomp::settings::wheel_mode.Set("auto");
}

// Gears on a shifter with its own USB plug (gear_other) belong to that device's buttons alone: the wheel's
// generic Back and Start stay, and the setup's test page names only the gear.
void ShifterOnOtherDeviceGears() {
    DropProfiles();
    std::ofstream("wheel_profiles.ini") << "[046d:c29b]\n"
                                           "steer_axis = 0\n"
                                           "gear_other.1 = 044f:b660 8\n"
                                           "gear_other.2 = 044f:b660 9\n"
                                           "gear_other.r = 044f:b660 14\n";
    larecomp::settings::wheel_mode.Set("wheel");
    Virtual wheel, shifter;
    shifter.Plug(0x044f, 0xb660, "test shifter", SDL_JOYSTICK_TYPE_UNKNOWN, 0, 15);
    wheel.Plug(0x046d, 0xc29b, "test G27 base", SDL_JOYSTICK_TYPE_WHEEL, 4, 15, 1);
    wheel.Axis(0, 1200);
    CHECK(Until([] { return WheelPresent(); }));
    Wait(1500);
    Wait(100);
    shifter.Button(8, true);
    Wait(150);
    CHECK(Drive().buttons == 0);  // the shifter's button 8 is not the wheel's Back
    shifter.Button(8, false);
    Wait(100);

    OpenSetup();
    CHECK(OnStep(Step::kStart));
    SendSetup(SetupCommand::kTest);
    CHECK(OnStep(Step::kTest));
    Wait(100);
    shifter.Button(8, true);
    CHECK(Until([] { return ReadSetup().test_buttons == "gear 1"; }));
    shifter.Button(8, false);
    CHECK(Until([] { return ReadSetup().test_buttons.empty(); }));
    shifter.Button(9, true);
    CHECK(Until([] { return ReadSetup().test_buttons == "gear 2"; }));
    shifter.Button(9, false);
    CHECK(Until([] { return ReadSetup().test_buttons.empty(); }));
    shifter.Button(14, true);
    CHECK(Until([] { return ReadSetup().test_buttons == "gear R"; }));
    shifter.Button(14, false);
    CHECK(Until([] { return ReadSetup().test_buttons.empty(); }));
    wheel.Button(8, true);
    CHECK(Until([] { return ReadSetup().test_buttons == "Back"; }));
    wheel.Button(8, false);
    CHECK(Until([] { return ReadSetup().test_buttons.empty(); }));
    wheel.Button(9, true);
    CHECK(Until([] { return ReadSetup().test_buttons == "Start"; }));
    wheel.Button(9, false);
    CHECK(Until([] { return ReadSetup().test_buttons.empty(); }));
    SendSetup(SetupCommand::kCancel);
    CHECK(Until([] { return !SetupIsOpen(); }));
    shifter.Unplug();
    wheel.Unplug();
    CHECK(Until([] { return !WheelPresent(); }));
    larecomp::settings::wheel_mode.Set("auto");
}

}  // namespace

// The devices act in real time, so two programs share the work: this one, and larecomp_wheel_twin_test with the wheels
// that are listed twice, look the same or stay silent.
#ifdef LARECOMP_WHEEL_TWIN_TEST
constexpr bool kSecondHalf = true;
#else
constexpr bool kSecondHalf = false;
#endif

int main(int argc, char** argv) {
    const std::filesystem::path folder = argc > 1 ? std::filesystem::path(argv[1])
                                                  : std::filesystem::temp_directory_path() /
                                                        (kSecondHalf ? "larecomp_wheel_twin_test" : "larecomp_wheel_io_test");
    std::filesystem::create_directories(folder);
    std::filesystem::current_path(folder);
    std::filesystem::remove("wheel_profiles.ini");
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    // The gamepad layer too: with a shared SDL the wheel thread waits for the pad driver to start it.
    if (!SDL_InitSubSystem(SDL_INIT_JOYSTICK) || !SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
        std::printf("SDL: %s\n", SDL_GetError());
        return 1;
    }
    EarlyInit();
    Wait(500);
    if (kSecondHalf) {
        ListedTwice();
        SilentUntilTurned();
        UntouchedAtStart();
        BrakeThatRestsOff();
        OtherBrakeThatRestsOff();
        StaysOnSdl();
        EqualDevices();
        EqualThroughDirectInput();
    } else {
        ThreeDevices();
        ThroughDirectInput();
        MappedDevice();
        CombinedByTheWheelsButtons(32767);
        CombinedByTheWheelsButtons(-32767);
        ShifterOfItsOwn();
        G27ShifterGears();
        PlayerButtonLinesStay();
        GearOnStandardButtons();
        NoShifterKeepsBackStart();
        ShifterOnOtherDeviceGears();
        Question();
    }
    std::printf(g_failed ? "%d check(s) failed\n" : "passed\n", g_failed);
    std::fflush(stdout);
    std::_Exit(g_failed ? 1 : 0);  // the wheel thread never ends
}
