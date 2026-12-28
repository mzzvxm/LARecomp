// See wheel_input.h. The pieces:
//
//   Wheel thread    owns this exe's own copy of SDL (on the 0.10 line the SDK's is a different instance
//                   inside rexruntime.dll, so its joystick layer is invisible from here and the thread
//                   starts, hints and polls its own: see mc_engine/input/sdl_instance.h). Starts SDL's
//                   joystick subsystem, looks for wheels once a second, opens / closes them and
//                   samples the open one every few milliseconds into a snapshot. FFB (item 5) will
//                   run on this same thread: it is the only thread that calls SDL.
//   Snapshot        steer / throttle / brake in 0..1 and the X360 button bits, plus a timestamp.
//   Policy          wheel_mode: which of the wheel and the gamepad drives this poll. Runs on the
//                   guest's input thread, on the latest snapshot.
//   ApplyToState()  writes the result over the pad state the guest is about to read.
//
// Everything about a particular wheel that is a guess lives in a profile
// (wheel_profiles.ini, or the generic defaults below), never in the code: the axis
// order of a wheel is not something SDL can tell us, and nobody who can test this has
// every model. Each wheel that gets opened writes wheel_report.txt with what SDL saw, so
// a tester's first run is enough to write its profile.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include "wheel_input.h"
#include "settings/immortal.h"
#include "wheel_ffb.h"
#include "wheel_multi_core.h"
#include "wheel_setup_view.h"
#include "wheel_use_core.h"

#include "settings/larecomp_settings.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_joystick.h>

#include <algorithm>
#include <climits>
#include <filesystem>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>
#include <set>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "larecomp_log.h"
#include "mc_engine/input/own_sdl.h"
#include "mc_engine/input/keyboard_steering_policy.h"
#include "mc_engine/input/sdl_instance.h"
#include "wheel_dinput.h"
#include "wheel_file.h"

namespace larecomp::wheel {

namespace {

using Clock = std::chrono::steady_clock;
std::atomic<bool> g_steer_wheel_allowed{false};
std::atomic<bool> g_steer_fake_wheel{false};

// X_INPUT_GAMEPAD bits.
constexpr uint16_t kDpadUp = 0x0001, kDpadDown = 0x0002, kDpadLeft = 0x0004, kDpadRight = 0x0008;
constexpr uint16_t kStart = 0x0010, kBack = 0x0020, kL3 = 0x0040, kR3 = 0x0080;
constexpr uint16_t kLb = 0x0100, kRb = 0x0200, kBtnA = 0x1000, kBtnB = 0x2000, kBtnX = 0x4000,
                   kBtnY = 0x8000;
// What works from either device whoever is driving: menus and navigation.
constexpr uint16_t kMenuMask = kStart | kBack | kBtnA | kBtnB | kDpadUp | kDpadDown | kDpadLeft |
                               kDpadRight;

constexpr int kMaxAxes = 16;
constexpr int kNoGear = 100;
constexpr int kMaxButtons = 32;

struct Profile {
    std::string name = "generic";
    std::string origin = "built-in defaults";
    bool own = false;  // its owner set this model up (wheel_profiles.ini)
    bool has_steering = false;  // this model's own section names a steering axis, as the setup writes it
    int steer_axis = 0;
    int throttle_axis = -1;  // -1: found by the rest-position heuristic
    int brake_axis = -1;
    int clutch_axis = -1;
    bool invert_steer = false;
    bool invert_throttle = false;
    bool invert_brake = false;
    bool combined_pedals = false;  // one axis, centred: throttle one way, brake the other
    std::array<uint16_t, kMaxButtons> button{};
    std::array<bool, kMaxButtons> button_written{};  // given by button.N in the profile, not just the generic layout
    bool hat_dpad = true;
    // Optional per-model calibration. Unset values are measured: a pedal's rest is read when the wheel
    // is opened, its full travel is the far end of the axis (or what auto-range has seen).
    int device_range = 0;        // degrees lock to lock the wheel is set to; 0 = the wheel_device_range cvar
    int steer_center = 0;        // raw steering value that means straight ahead
    int pedal_rest[3] = {INT_MIN, INT_MIN, INT_MIN};   // throttle, brake, clutch
    int pedal_full[3] = {INT_MIN, INT_MIN, INT_MIN};
    // H-shifter: the button each lever position presses, -1 where the wheel has none. [0] reverse,
    // [1]..[7] first to seventh. Nothing is emulated unless at least one is set.
    std::array<int, 8> gear_button = {-1, -1, -1, -1, -1, -1, -1, -1};
    multi::Others other;  // pedals, buttons and gears on devices of their own (wheel_multi_core.h)
};

// Buttons guessed for a wheel nobody has described: face buttons, then the two paddles. SDL's
// button order for a wheel is the device's own, so this is a starting point for the report and
// the profile, not a promise.
Profile GenericProfile() {
    Profile p;
    p.button[0] = kBtnA;
    p.button[1] = kBtnB;
    p.button[2] = kBtnX;
    p.button[3] = kBtnY;
    p.button[4] = kRb;  // right paddle
    p.button[5] = kLb;  // left paddle
    p.button[8] = kBack;
    p.button[9] = kStart;
    return p;
}

// An open joystick other than the wheel that the profile takes controls from: a pedal set, a handbrake, a rim
// or a shifter with its own USB plug. The setup reads every joystick through one of these too.
struct Extra : multi::Input {
    multi::Id ids;
    SDL_JoystickID id = 0;
    SDL_Joystick* js = nullptr;
    dinput::Pad* di = nullptr;
    dinput::Pad* di_wait = nullptr;  // opened once and kept, read only while SDL sends nothing
    int di_sends = 0;                // ticks in a row it sent while SDL did not
    bool di_tried = false;
    std::vector<SDL_Joystick*> twins;  // the other joysticks listed with the same ids, open beside js
    std::string name;
    int naxes = 0, nbuttons = 0, nhats = 0;
    multi::ReadState state;
    Clock::time_point zero_since{};
    int Axes() const override { return naxes; }
    int Buttons() const override { return nbuttons; }
    int Hats() const override { return nhats; }
    int Axis(int i) const override { return di ? dinput::Axis(di, i) : SDL_GetJoystickAxis(js, i); }
    bool Button(int i) const override { return di ? dinput::Button(di, i) : SDL_GetJoystickButton(js, i); }
    int Hat(int i) const override { return di ? dinput::Hat(di, i) : int(SDL_GetJoystickHat(js, i)); }
};

struct Device {
    SDL_JoystickID id = 0;
    SDL_Joystick* js = nullptr;
    bool virt = false;
    std::string name;
    uint16_t vid = 0, pid = 0;
    int naxes = 0, nbuttons = 0, nhats = 0;
    std::array<int16_t, kMaxAxes> rest{};
    Profile prof;
    int throttle = -1, brake = -1, clutch = -1;  // resolved
    std::array<int, kMaxAxes> seen{};            // farthest pedal travel seen (auto-range); INT_MIN = none yet
    dinput::Pad* di = nullptr;  // when set, the state is read through DirectInput instead of SDL
    dinput::Pad* di_wait = nullptr;    // opened once and kept, read only while SDL sends nothing
    int di_sends = 0;                  // ticks in a row it sent while SDL did not
    bool di_tried = false;
    std::vector<SDL_Joystick*> twins;  // the other joysticks listed with the same ids, open beside js
    use::Use use;             // whether the player has used this wheel (wheel_use_core.h)
    bool setup_done = false;  // its setup was finished this session
    use::PedalZero pedal_zero[2];  // throttle, brake
    bool pedal_heard[2] = {};      // the pedal's axis on this device has sent something
    bool in_use = false;
    bool at_start = false;    // found while the game was starting
    bool ffb_opened = false;
    std::vector<Extra> extra;  // the profile's other devices that are connected now
    Device() { seen.fill(INT_MIN); }
};

int Ax(const Device& d, int i) { return d.di ? dinput::Axis(d.di, i) : SDL_GetJoystickAxis(d.js, i); }
bool Bt(const Device& d, int i) { return d.di ? dinput::Button(d.di, i) : SDL_GetJoystickButton(d.js, i); }
int Ht(const Device& d, int i) { return d.di ? dinput::Hat(d.di, i) : int(SDL_GetJoystickHat(d.js, i)); }

// ---------------------------------------------------------------------------
// State. Thread-owned unless said otherwise; heap-allocated and never freed, because the
// wheel thread can outlive static destruction at exit.
// ---------------------------------------------------------------------------

struct WheelFrame {
    float steer = 0.0f;     // -1 left .. 1 right, already in the game's range
    float throttle = 0.0f;  // 0..1
    float brake = 0.0f;
    uint16_t buttons = 0;   // X_INPUT_GAMEPAD bits
    float pos = 0.0f;       // steering position over the game's lock-to-lock range, no deadzone (for FFB)
    float pos_raw = 0.0f;   // the same over the wheel's own range
    int shifter = kNoGear;  // H-shifter lever: -1 reverse, 1..7, kNoGear in neutral or without one
};

struct Shared {
    // Wheel thread only.
    Device dev;
    bool have_dev = false;
    std::set<std::string> missing;  // profile devices already reported as not connected
    Clock::time_point last_scan{};
    SDL_JoystickID virtual_id = 0;
    SDL_Joystick* virtual_js = nullptr;
    bool sdl_up = false;
    std::filesystem::file_time_type ini_time{};
    std::string inventory;
    float key_steer = 0.0f;
    Clock::time_point key_last{};

    // Published by the wheel thread, read by the guest's.
    std::mutex snap_mutex;
    bool snap_present = false;
    WheelFrame snap_frame;
    Clock::time_point snap_stamp{};
    std::atomic<int64_t> steer_sample_ns{0};

    // Guest-side policy, behind its own lock.
    std::mutex policy_mutex;
    bool wheel_active = true;
    Clock::time_point trace_stamp{};
    Clock::time_point zero_since{};   // when every axis and button of the wheel started reading exactly 0
    bool input_dead = false;          // ... for long enough that the wheel is taken for silent
    bool ffb_released = false;        // the force-feedback handle was closed to see if it was starving the input
    bool ffb_returned = false;        // ... and was opened again once the wheel sent: a second release is for good
    bool was_present = false;
    Clock::time_point last_switch{};
    use::Handover handover;

    // The car, from the HUD hook.
    std::mutex tele_mutex;
    int tele_gear = 0;
    float tele_speed = 0.0f;
    float tele_forward = 0.0f;  // along the car's length, below 0 while it backs
    Clock::time_point tele_stamp{};

    // H-shifter emulation (guest input thread, under policy_mutex).
    use::LeverReverse lever_reverse;
    int sh_request = kNoGear;          // the lever position being waited on
    Clock::time_point sh_request_since{};
    int sh_pulse = 0;                  // 0 idle, 1 pressed, 2 released
    int sh_dir = 0;                    // +1 up (RB), -1 down (LB)
    Clock::time_point sh_phase_since{};
    int sh_gear_at_press = 0;
    int sh_pulses_sent = 0;
    bool sh_warned = false;

    SDL_JoystickID ffb_id = 0;  // the joystick force feedback was last opened for
    std::atomic<int> transmission{-1};  // 1 Manual, 0 Automatic, -1 the game has not said
    bool lever_moved = false;           // a shifter position was read during this setup
    std::atomic<bool> driving{true};    // the wheel (not the pad) is driving; read by the FFB engine
    std::atomic<bool> pedals_given{false};  // the last poll put the wheel's pedals on the guest's triggers
    std::atomic<uint64_t> frame{0};     // guest input frames, from NoteInputFrame()
    uint64_t sh_press_frame = 0;        // the frame a shift press began on
    uint64_t sh_release_frame = 0;      // the frame it was let go on

    // The setup window (wheel_setup_view.h).
    std::atomic<bool> setup_open{false};
    std::atomic<bool> setup_ask{false};  // open it on the question
    std::mutex setup_mutex;              // the two below
    std::vector<std::pair<SetupCommand, int>> setup_commands;
    SetupView setup_view;
    // Wheel thread only.
    bool setup_running = false;
    std::string setup_page;              // wheel_setup_page as last seen
    setup::Machine machine;
    std::vector<Extra> sticks;           // every joystick the setup listens to
    std::map<SDL_JoystickID, std::array<int, kMaxAxes>> stick_start;  // to show only axes that have done something
    Clock::time_point stick_scan{};

    std::string offered;                 // vid:pid already asked about this session (wheel thread)
    std::string setup_finished;          // vid:pid whose setup was just finished (wheel thread)
    Clock::time_point sdl_since{};       // when the joystick layer came up
    std::atomic<bool> any_wheel{false};  // a wheel is open (wheel thread); read by the HUD hook
    std::atomic<uint32_t> arrivals{0};   // times a wheel came into use (WheelArrivals)
    std::atomic<bool> started{false};
};

Shared& S() {
    static Shared* s = new Shared();
    return *s;
}

std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Hex4(uint16_t v) {
    char b[8];
    std::snprintf(b, sizeof(b), "%04x", v);
    return b;
}

// Models SDL does not always call a wheel. Classification only: nothing here says how the axes
// are laid out. Logitech: Driving Force/MOMO/DFGT/G25/G27/G29. Thrustmaster: T150, T300RS, TMX,
// T-GT, TX, T500RS.
bool KnownWheel(uint16_t vid, uint16_t pid) {
    if (vid == 0x046d) {
        switch (pid) {
            case 0xc294: case 0xc295: case 0xc298: case 0xc299: case 0xc29a: case 0xc29b:
            case 0xc24f:
                return true;
        }
    }
    if (vid == 0x044f) {
        switch (pid) {
            case 0xb65d: case 0xb65e: case 0xb66d: case 0xb66e: case 0xb66f: case 0xb677:
            case 0xb67e: case 0xb689: case 0xb669: case 0xb664:
                return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Profiles (wheel_profiles.ini)
//
//   [046d:c24f]            or [default]
//   name = Logitech G29
//   steer_axis = 0
//   throttle_axis = 2
//   brake_axis = 3
//   clutch_axis = 1
//   combined_pedals = 0
//   invert_steer = 0
//   button.4 = RB          A B X Y LB RB START BACK L3 R3 UP DOWN LEFT RIGHT NONE
// ---------------------------------------------------------------------------

uint16_t ButtonByName(const std::string& n) {
    static const std::map<std::string, uint16_t>& m = *new const std::map<std::string, uint16_t>{
        {"a", kBtnA}, {"b", kBtnB}, {"x", kBtnX}, {"y", kBtnY}, {"lb", kLb}, {"rb", kRb},
        {"start", kStart}, {"back", kBack}, {"l3", kL3}, {"r3", kR3}, {"up", kDpadUp},
        {"down", kDpadDown}, {"left", kDpadLeft}, {"right", kDpadRight}, {"none", 0}};
    auto it = m.find(Lower(n));
    return it == m.end() ? 0 : it->second;
}

std::string Trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

bool ParseBool(const std::string& v) {
    const std::string l = Lower(v);
    return l == "1" || l == "true" || l == "yes" || l == "on";
}

void ApplyKey(Profile& p, const std::string& key, const std::string& val) {
    if (p.other.ApplyKey(key, val)) return;
    if (key == "name") p.name = val;
    else if (key == "steer_axis") p.steer_axis = std::atoi(val.c_str());
    else if (key == "throttle_axis") p.throttle_axis = std::atoi(val.c_str());
    else if (key == "brake_axis") p.brake_axis = std::atoi(val.c_str());
    else if (key == "clutch_axis") p.clutch_axis = std::atoi(val.c_str());
    else if (key == "invert_steer") p.invert_steer = ParseBool(val);
    else if (key == "invert_throttle") p.invert_throttle = ParseBool(val);
    else if (key == "invert_brake") p.invert_brake = ParseBool(val);
    else if (key == "combined_pedals") p.combined_pedals = ParseBool(val);
    else if (key == "hat_dpad") p.hat_dpad = ParseBool(val);
    else if (key == "device_range") p.device_range = std::atoi(val.c_str());
    else if (key == "steer_center") p.steer_center = std::atoi(val.c_str());
    else if (key == "throttle_rest") p.pedal_rest[0] = std::atoi(val.c_str());
    else if (key == "brake_rest") p.pedal_rest[1] = std::atoi(val.c_str());
    else if (key == "clutch_rest") p.pedal_rest[2] = std::atoi(val.c_str());
    else if (key == "throttle_full") p.pedal_full[0] = std::atoi(val.c_str());
    else if (key == "brake_full") p.pedal_full[1] = std::atoi(val.c_str());
    else if (key == "clutch_full") p.pedal_full[2] = std::atoi(val.c_str());
    else if (key.rfind("gear.", 0) == 0) {
        const std::string g = key.substr(5);
        const int idx = (g == "r") ? 0 : std::atoi(g.c_str());
        if (idx >= 0 && idx < 8) p.gear_button[size_t(idx)] = std::atoi(val.c_str());
    }
    else if (key.rfind("button.", 0) == 0) {
        const int n = std::atoi(key.c_str() + 7);
        if (n >= 0 && n < kMaxButtons) {
            p.button[size_t(n)] = ButtonByName(val);
            p.button_written[size_t(n)] = true;
        }
    }
}

// Reads the section for vid:pid, falling back to [default]; both on top of the generic profile.
// The exact section is applied after [default] whatever order they sit in the file.
Profile LoadProfile(uint16_t vid, uint16_t pid) {
    Profile p = GenericProfile();
    std::ifstream in("wheel_profiles.ini");
    if (!in) return p;
    const std::string want = Hex4(vid) + ":" + Hex4(pid);
    std::vector<std::pair<std::string, std::string>> def_keys, exact_keys;
    std::string section;
    std::string line;
    while (std::getline(in, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line.front() == '[' && line.back() == ']') {
            section = Lower(line.substr(1, line.size() - 2));
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = Lower(Trim(line.substr(0, eq)));
        const std::string val = Trim(line.substr(eq + 1));
        if (section == "default") def_keys.emplace_back(key, val);
        else if (section == want) exact_keys.emplace_back(key, val);
    }
    for (const auto& kv : def_keys) ApplyKey(p, kv.first, kv.second);
    for (const auto& kv : exact_keys) ApplyKey(p, kv.first, kv.second);
    for (const auto& kv : exact_keys) p.own = p.own || use::SetUpKey(kv.first);
    for (const auto& kv : exact_keys) p.has_steering = p.has_steering || kv.first == "steer_axis";
    if (!exact_keys.empty()) p.origin = "wheel_profiles.ini [" + want + "]";
    else if (!def_keys.empty()) p.origin = "wheel_profiles.ini [default]";
    // A wheel button named as an H-shifter gear is only a gear: the generic layout's meaning for it
    // (Back, Start, A, B, X, Y, LB or RB) goes. A meaning the player wrote with button.N, in their
    // model's section or in [default], stays.
    for (int g = 0; g < 8; ++g) {
        const int b = p.gear_button[size_t(g)];
        if (b >= 0 && b < kMaxButtons && !p.button_written[size_t(b)]) p.button[size_t(b)] = 0;
    }
    return p;
}

// ---------------------------------------------------------------------------
// Opening a wheel (wheel thread)
// ---------------------------------------------------------------------------

bool MatchesWheelDevice(SDL_JoystickID id, const std::string& want, uint16_t vid, uint16_t pid,
                        const char* name) {
    const std::string w = Lower(want);
    if (w == "off") return false;
    if (w == "auto") {
        // A device the setup was run on counts too, whatever SDL calls it.
        return SDL_GetJoystickTypeForID(id) == SDL_JOYSTICK_TYPE_WHEEL || KnownWheel(vid, pid) ||
               (SDL_GetJoystickTypeForID(id) != SDL_JOYSTICK_TYPE_GAMEPAD && LoadProfile(vid, pid).has_steering);
    }
    if (w.size() == 9 && w[4] == ':') return w == Hex4(vid) + ":" + Hex4(pid);
    return name && Lower(name).find(w) != std::string::npos;
}

void WriteReport(const Device& d, SDL_JoystickID id) {
    char guid[64] = {};
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid, sizeof(guid));
    std::ofstream out("wheel_report.txt", std::ios::app);
    if (!out) return;
    out << "=== wheel opened ===\n";
    out << "name: " << d.name << "\n";
    out << "vid:pid " << Hex4(d.vid) << ":" << Hex4(d.pid) << "   guid " << guid << "\n";
    out << "sdl type: " << int(SDL_GetJoystickTypeForID(id)) << " (wheel = " << int(SDL_JOYSTICK_TYPE_WHEEL)
        << ")   virtual: " << (d.virt ? "yes" : "no") << "\n";
    out << "axes " << d.naxes << "  buttons " << d.nbuttons << "  hats " << d.nhats << "\n";
    out << "axis rest values (as read when the device was opened -- keep the pedals released):\n";
    for (int i = 0; i < d.naxes && i < kMaxAxes; ++i) {
        out << "  axis " << i << ": " << d.rest[size_t(i)] << "\n";
    }
    out << "profile: " << d.prof.name << " (" << d.prof.origin << ")\n";
    out << "  steer " << d.prof.steer_axis << "  throttle " << d.throttle << "  brake " << d.brake
        << "  clutch " << d.clutch << "  combined_pedals " << d.prof.combined_pedals << "\n";
    out << "  device_range " << (d.prof.device_range > 0 ? d.prof.device_range : larecomp::settings::wheel_device_range.Get())
        << "  steer_center " << d.prof.steer_center << "\n";
    for (int i = 0; i < 3; ++i) {
        static const char* names[3] = {"throttle", "brake", "clutch"};
        out << "  " << names[i] << " rest "
            << (d.prof.pedal_rest[i] != INT_MIN ? std::to_string(d.prof.pedal_rest[i]) : "(measured)") << "  full "
            << (d.prof.pedal_full[i] != INT_MIN ? std::to_string(d.prof.pedal_full[i]) : "(far end / auto-range)")
            << "\n";
    }
    out << "  h-shifter: ";
    bool any_gear = false;
    for (int g = 0; g < 8; ++g) {
        if (d.prof.gear_button[size_t(g)] >= 0) {
            out << (g == 0 ? std::string("R") : std::to_string(g)) << "=button "
                << d.prof.gear_button[size_t(g)] << " ";
            any_gear = true;
        }
    }
    out << (any_gear ? "\n" : "none (set gear.1 = N ... gear.7 = N, gear.r = N in the profile)\n");
    if (!d.prof.other.Devices().empty()) {
        out << "  on other devices (connected or not):\n" << d.prof.other.Lines();
    }
    out << "To change any of this, add a section to wheel_profiles.ini next to the exe:\n"
        << "  [" << Hex4(d.vid) << ":" << Hex4(d.pid) << "]\n"
        << "  steer_axis = N\n  throttle_axis = N\n  brake_axis = N\n  invert_throttle = 0\n"
        << "  button.4 = RB\n\n";
}

// Pedal axes are the ones that rest at an end of their range. That is the one thing every
// wheel agrees on, so it picks candidates without knowing the model; their order is a guess
// (lowest index = throttle) that the profile overrides.
void ResolveAxes(Device& d) {
    d.throttle = d.prof.throttle_axis;
    d.brake = d.prof.brake_axis;
    d.clutch = d.prof.clutch_axis;
    // With pedals on another device nothing is guessed on the wheel, and a pedal named there is not also read here.
    bool pedals_elsewhere = false;
    for (const multi::OtherAxis& a : d.prof.other.pedal) pedals_elsewhere = pedals_elsewhere || a.Set();
    if (pedals_elsewhere) {
        if (d.prof.other.pedal[0].Set()) d.throttle = -1;
        if (d.prof.other.pedal[1].Set()) d.brake = -1;
        if (d.prof.other.pedal[2].Set()) d.clutch = -1;
        return;
    }
    std::vector<int> cand;
    for (int i = 0; i < d.naxes && i < kMaxAxes; ++i) {
        if (i == d.prof.steer_axis) continue;
        if (std::abs(int(d.rest[size_t(i)])) >= 26000) cand.push_back(i);
    }
    auto taken = [&](int i) {
        return i == d.throttle || i == d.brake || i == d.clutch || i == d.prof.steer_axis;
    };
    auto next = [&]() {
        for (int i : cand) {
            if (!taken(i)) return i;
        }
        return -1;
    };
    if (d.throttle < 0) d.throttle = next();
    if (d.brake < 0) d.brake = next();
    if (d.clutch < 0) d.clutch = next();
}

// Some drivers (a Thrustmaster TMX, a Fanatec) report every axis as 0 until the first real poll has come in, which
// would make a pedal at rest (32767) look like a pedal that moved. Polls until some axis reads non-zero, for at
// most `ms`; a wheel that really is all zero just costs the wait.
void SettleAxes(SDL_Joystick* js, int naxes, int ms) {
    const auto t0 = Clock::now();
    do {
        SDL_UpdateJoysticks();
        for (int i = 0; i < naxes; ++i) {
            if (SDL_GetJoystickAxis(js, i) != 0) return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while (std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count() < ms);
}

void OpenDevice(Shared& sh, SDL_JoystickID id, bool virt) {
    SDL_Joystick* js = SDL_OpenJoystick(id);
    if (!js) {
        LARECOMP_APP_WARN("[wheel] could not open joystick {}: {}", id, SDL_GetError());
        return;
    }
    Device d;
    d.id = id;
    d.js = js;
    d.virt = virt;
    const char* nm = SDL_GetJoystickNameForID(id);
    d.name = nm ? nm : "(unnamed)";
    d.vid = SDL_GetJoystickVendorForID(id);
    d.pid = SDL_GetJoystickProductForID(id);
    d.naxes = std::min(SDL_GetNumJoystickAxes(js), kMaxAxes);
    d.nbuttons = std::min(SDL_GetNumJoystickButtons(js), kMaxButtons);
    d.nhats = SDL_GetNumJoystickHats(js);
    if (!virt) SettleAxes(js, d.naxes, 800);
    for (int i = 0; i < d.naxes; ++i) {
        // The state at open, but some drivers report 0 there until the first real poll: then the
        // current reading is the better rest position (pedals released, as the report asks).
        Sint16 v = 0;
        const Sint16 cur = SDL_GetJoystickAxis(js, i);
        if (!SDL_GetJoystickAxisInitialState(js, i, &v) || (v == 0 && cur != 0)) v = cur;
        d.rest[size_t(i)] = v;
    }
    d.prof = LoadProfile(d.vid, d.pid);
    ResolveAxes(d);
    WriteReport(d, id);
    LARECOMP_APP_INFO(
        "[wheel] opened '{}' {}:{} axes={} buttons={} hats={} profile={} ({}) steer={} throttle={} "
        "brake={} clutch={}",
        d.name, Hex4(d.vid), Hex4(d.pid), d.naxes, d.nbuttons, d.nhats, d.prof.name, d.prof.origin,
        d.prof.steer_axis, d.throttle, d.brake, d.clutch);
    if ((d.throttle < 0 && !d.prof.other.pedal[0].Set()) || (d.brake < 0 && !d.prof.other.pedal[1].Set())) {
        LARECOMP_APP_WARN(
            "[wheel] '{}': could not tell the pedal axes apart from their rest positions (throttle={} "
            "brake={}). See wheel_report.txt and set throttle_axis / brake_axis in wheel_profiles.ini.",
            d.name, d.throttle, d.brake);
    }
    d.at_start = Clock::now() - sh.sdl_since < std::chrono::seconds(10);
    if (sh.setup_finished == Hex4(d.vid) + ":" + Hex4(d.pid)) {
        d.setup_done = true;
        sh.setup_finished.clear();
    }
    sh.dev = std::move(d);
    sh.have_dev = true;
    {
        std::error_code ec;
        sh.ini_time = std::filesystem::last_write_time("wheel_profiles.ini", ec);
    }
    {
        const int dev = sh.dev.prof.device_range > 0 ? sh.dev.prof.device_range : larecomp::settings::wheel_device_range.Get();
        const int game = larecomp::settings::wheel_game_range.Get();
        LARECOMP_APP_INFO("[wheel] steering scale: the wheel is taken to be set to {} deg lock to lock, the game reaches "
                          "full lock at {} deg (x{:.2f}); if that is not what the wheel's driver is set to, set "
                          "device_range in wheel_profiles.ini", dev, game, double(dev) / double(std::max(1, game)));
    }
}

// A wheel may be listed twice with only one of the two fed, and the fed one may rest at exactly zero, so no look at
// either says which it is. Both are kept open and whichever sends something is the one read.
bool Sends(SDL_Joystick* js) {
    for (int i = 0; i < SDL_GetNumJoystickAxes(js); ++i) {
        if (SDL_GetJoystickAxis(js, i) != 0) return true;
    }
    for (int i = 0; i < SDL_GetNumJoystickButtons(js); ++i) {
        if (SDL_GetJoystickButton(js, i)) return true;
    }
    for (int i = 0; i < SDL_GetNumJoystickHats(js); ++i) {
        if (SDL_GetJoystickHat(js, i) != 0) return true;
    }
    return false;
}

// DirectInput takes over only after it has sent for this many ticks in a row with SDL still at zero: a movement that
// lands between the two reads of one tick shows in DirectInput alone, and in SDL a tick later.
constexpr int kDiTicks = 25;

// Whether another device with the same ids as `js` is listed. DirectInput is opened by the ids alone, so what it
// reads could then be the other one's: it is neither opened nor switched to while that one is there.
bool HasEqualOther(SDL_Joystick* js) {
    const SDL_JoystickID own = SDL_GetJoystickID(js);
    int n = 0;
    SDL_JoystickID* ids = SDL_GetJoysticks(&n);
    bool found = false;
    for (int i = 0; ids && i < n && !found; ++i) {
        found = ids[i] != own && !SDL_IsJoystickVirtual(ids[i]) &&
                SDL_GetJoystickVendorForID(ids[i]) == SDL_GetJoystickVendorForID(own) &&
                SDL_GetJoystickProductForID(ids[i]) == SDL_GetJoystickProductForID(own) &&
                !multi::MaybeSameDevice(SDL_GetJoystickPathForID(own), SDL_GetJoystickPathForID(ids[i]));
    }
    SDL_free(ids);
    return found;
}

bool DirectInputSends(SDL_Joystick* js, dinput::Pad* wait, int& sends) {
    dinput::Poll(wait);
    sends = dinput::Live(wait) ? sends + 1 : 0;
    return sends >= kDiTicks && !HasEqualOther(js);
}

void CloseTwins(std::vector<SDL_Joystick*>& twins) {
    for (SDL_Joystick* t : twins) SDL_CloseJoystick(t);
    twins.clear();
}

// Opens the twins of `own` that are not open yet and lets go of the unplugged ones.
void KeepTwins(std::vector<SDL_Joystick*>& twins, SDL_JoystickID own, const SDL_JoystickID* ids, int n) {
    for (size_t i = 0; i < twins.size();) {
        if (SDL_JoystickConnected(twins[i])) {
            ++i;
            continue;
        }
        SDL_CloseJoystick(twins[i]);
        twins.erase(twins.begin() + std::ptrdiff_t(i));
    }
    if (SDL_IsJoystickVirtual(own)) return;
    const uint16_t vid = SDL_GetJoystickVendorForID(own), pid = SDL_GetJoystickProductForID(own);
    for (int i = 0; i < n; ++i) {
        if (ids[i] == own || SDL_IsJoystickVirtual(ids[i]) || SDL_GetJoystickVendorForID(ids[i]) != vid ||
            SDL_GetJoystickProductForID(ids[i]) != pid ||
            !multi::MaybeSameDevice(SDL_GetJoystickPathForID(own), SDL_GetJoystickPathForID(ids[i]))) {
            continue;
        }
        bool have = false;
        for (SDL_Joystick* t : twins) have = have || SDL_GetJoystickID(t) == ids[i];
        if (have) continue;
        if (SDL_Joystick* js = SDL_OpenJoystick(ids[i])) twins.push_back(js);
    }
}

// The twin that sends something while `js` sends nothing, or -1.
int FedTwin(SDL_Joystick* js, const std::vector<SDL_Joystick*>& twins) {
    if (Sends(js)) return -1;
    for (size_t i = 0; i < twins.size(); ++i) {
        if (SDL_JoystickConnected(twins[i]) && Sends(twins[i])) return int(i);
    }
    return -1;
}

void CloseExtra(Extra& x) {
    CloseTwins(x.twins);
    dinput::Close(x.di_wait);
    x.di_wait = nullptr;
    dinput::Close(x.di);
    x.di = nullptr;
    if (x.js) SDL_CloseJoystick(x.js);
    x.js = nullptr;
}

void CloseExtras(Shared& sh) {
    for (Extra& x : sh.dev.extra) CloseExtra(x);
    sh.dev.extra.clear();
    sh.missing.clear();
}

// The twin that has sent something in this run, by vid:pid. Its path tells it from the other; where there is none,
// its number of axes. Wheel thread only.
std::map<uint32_t, std::string> g_fed_twin;
std::map<uint32_t, SDL_JoystickID> g_fed_id;  // whose key that is, so that it is built once

std::string TwinKey(SDL_JoystickID id) {
    const char* path = SDL_GetJoystickPathForID(id);
    SDL_Joystick* js = SDL_OpenJoystick(id);
    const std::string key = std::string(path ? path : "") + "|" + std::to_string(js ? SDL_GetNumJoystickAxes(js) : 0);
    if (js) SDL_CloseJoystick(js);
    return key;
}

uint32_t VidPid(SDL_JoystickID id) {
    return uint32_t(SDL_GetJoystickVendorForID(id)) << 16 | SDL_GetJoystickProductForID(id);
}

void RememberFed(SDL_Joystick* js, const std::vector<SDL_Joystick*>& twins) {
    if (twins.empty() || !Sends(js)) return;
    const SDL_JoystickID id = SDL_GetJoystickID(js);
    SDL_JoystickID& last = g_fed_id[VidPid(id)];
    if (last == id) return;
    last = id;
    g_fed_twin[VidPid(id)] = TwinKey(id);
}

void Count(Extra& x) {
    x.naxes = std::min(SDL_GetNumJoystickAxes(x.js), kMaxAxes);
    x.nbuttons = std::min(SDL_GetNumJoystickButtons(x.js), kMaxButtons);
    x.nhats = SDL_GetNumJoystickHats(x.js);
}

// An open joystick as an Extra; js stays null when it cannot be opened.
Extra OpenExtra(SDL_JoystickID id) {
    Extra x;
    x.js = SDL_OpenJoystick(id);
    if (!x.js) {
        LARECOMP_APP_WARN("[wheel] could not open joystick {}: {}", id, SDL_GetError());
        return x;
    }
    x.id = id;
    x.ids = {SDL_GetJoystickVendorForID(id), SDL_GetJoystickProductForID(id)};
    const char* nm = SDL_GetJoystickNameForID(id);
    x.name = nm ? nm : "(unnamed)";
    Count(x);
    return x;
}

const Extra* FindExtra(const Device& d, multi::Id ids) {
    for (const Extra& x : d.extra) {
        if (x.ids == ids) return &x;
    }
    return nullptr;
}
Extra* FindExtra(Device& d, multi::Id ids) {
    for (Extra& x : d.extra) {
        if (x.ids == ids) return &x;
    }
    return nullptr;
}

// What the use rule sees of the profile's other controls: buttons in bits 32 and up, gears in the top byte.
void OtherUse(const Device& d, use::Raw& raw) {
    const multi::Others& o = d.prof.other;
    for (int i = 0; i < 3; ++i) {
        if (!o.pedal[i].Set()) continue;
        const Extra* x = FindExtra(d, o.pedal[i].dev);
        raw.pedal[i] = x ? x->state.Raw(*x, o.pedal[i].axis) : 0;
    }
    for (size_t i = 0; i < o.buttons.size() && i < 24; ++i) {
        const Extra* x = FindExtra(d, o.buttons[i].dev);
        if (x && o.buttons[i].button < x->nbuttons && x->Button(o.buttons[i].button)) raw.buttons |= uint64_t(1) << (32 + i);
    }
    for (int g = 0; g < 8; ++g) {
        const Extra* x = o.gear[size_t(g)].Set() ? FindExtra(d, o.gear[size_t(g)].dev) : nullptr;
        if (x && o.gear[size_t(g)].button < x->nbuttons && x->Button(o.gear[size_t(g)].button)) raw.buttons |= uint64_t(1) << (56 + g);
    }
}

// A device came or went: what it shows on arrival, or stops showing, is not the player using it.
void RebaseUse(Device& d, multi::Id ids) {
    const multi::Others& o = d.prof.other;
    uint64_t buttons = 0;
    unsigned pedals = 0;
    for (int i = 0; i < 3; ++i) {
        if (o.pedal[i].Set() && o.pedal[i].dev == ids) pedals |= 1u << i;
    }
    for (size_t i = 0; i < o.buttons.size() && i < 24; ++i) {
        if (o.buttons[i].dev == ids) buttons |= uint64_t(1) << (32 + i);
    }
    for (int g = 0; g < 8; ++g) {
        if (o.gear[size_t(g)].Set() && o.gear[size_t(g)].dev == ids) buttons |= uint64_t(1) << (56 + g);
    }
    use::Raw now;
    OtherUse(d, now);
    d.use.Rebase(buttons, now.buttons, pedals);
}

// Lets go of the other devices that were unplugged. Every tick, before they are read: a pulled device must not
// keep its last pedal position.
void DropGoneExtras(Shared& sh) {
    Device& d = sh.dev;
    for (size_t i = 0; i < d.extra.size();) {
        if (SDL_JoystickConnected(d.extra[i].js)) {
            ++i;
            continue;
        }
        const multi::Id ids = d.extra[i].ids;
        LARECOMP_APP_WARN("[wheel] '{}' ({}) was disconnected: its pedals and buttons are released until it is back",
                          d.extra[i].name, multi::Format(ids));
        CloseExtra(d.extra[i]);
        d.extra.erase(d.extra.begin() + std::ptrdiff_t(i));
        sh.missing.insert(multi::Format(ids));
        RebaseUse(d, ids);
    }
}

void CloseDevice(Shared& sh) {
    if (sh.have_dev && sh.dev.js) {
        ffb::DeviceClosing();  // the force-feedback handle goes before the joystick it belongs to
        CloseExtras(sh);
        dinput::Close(sh.dev.di_wait);
        dinput::Close(sh.dev.di);
        sh.dev.di = sh.dev.di_wait = nullptr;
        CloseTwins(sh.dev.twins);
        SDL_CloseJoystick(sh.dev.js);
        LARECOMP_APP_INFO("[wheel] closed '{}'", sh.dev.name);
    }
    sh.dev = Device{};
    sh.have_dev = false;
    sh.ffb_released = false;  // the next device opened gets its force feedback again
    sh.ffb_returned = false;
}

#ifdef _WIN32
bool WindowFocused() {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}
bool KeyDown(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
#else
constexpr int VK_NUMPAD0 = 0x60;
bool WindowFocused() { return false; }
bool KeyDown(int) { return false; }
#endif

// The virtual wheel: a test source that goes through SDL like a real one.
void FeedVirtual(Shared& sh) {
    if (!sh.virtual_js) return;
    const std::string rest_mode = larecomp::settings::wheel_virtual.Get();
    const int16_t rest = rest_mode == "high" ? 32767 : -32768;
    const int16_t pressed = rest_mode == "high" ? -32768 : 32767;
    float target = 0.0f;
    bool throttle = false, brake = false, lb = false, rb = false;
    bool gear_keys[7] = {};  // [0] reverse, [1]..[6]
    if (WindowFocused()) {
        if (KeyDown('A')) target -= 1.0f;
        if (KeyDown('D')) target += 1.0f;
        throttle = KeyDown('W');
        brake = KeyDown('S');
        lb = KeyDown('Q');
        rb = KeyDown('E');
        // Numpad 1-6 and 0 stand for the H-shifter's lever: first to sixth, reverse (buttons 12..17
        // and 18). Needs NumLock on; with it off Windows reads these keys as the arrows.
        for (int g = 1; g < 7; ++g) gear_keys[g] = KeyDown(VK_NUMPAD0 + g);
        gear_keys[0] = KeyDown(VK_NUMPAD0);
    }
    static float last_target = 0.0f;
    if (target != last_target) {
        last_target = target;
        LARECOMP_APP_INFO("[wheel] virtual wheel: steering key target {:+.0f}", target);
    }
    const Clock::time_point now = Clock::now();
    if (sh.key_last.time_since_epoch().count() == 0) sh.key_last = now;
    float dt = std::chrono::duration<float>(now - sh.key_last).count();
    sh.key_last = now;
    dt = std::min(dt, 0.1f);
    const bool returning = target == 0.0f || target * sh.key_steer < 0.0f;
    const float step = (returning ? 4.0f : 2.5f) * dt;
    if (sh.key_steer < target) sh.key_steer = std::min(sh.key_steer + step, target);
    else if (sh.key_steer > target) sh.key_steer = std::max(sh.key_steer - step, target);
    SDL_SetJoystickVirtualAxis(sh.virtual_js, 0, int16_t(std::lround(sh.key_steer * 32767.0f)));
    SDL_SetJoystickVirtualAxis(sh.virtual_js, 1, rest);  // clutch
    SDL_SetJoystickVirtualAxis(sh.virtual_js, 2, throttle ? pressed : rest);
    SDL_SetJoystickVirtualAxis(sh.virtual_js, 3, brake ? pressed : rest);
    SDL_SetJoystickVirtualButton(sh.virtual_js, 4, rb);
    SDL_SetJoystickVirtualButton(sh.virtual_js, 5, lb);
    for (int g = 1; g < 7; ++g) SDL_SetJoystickVirtualButton(sh.virtual_js, 11 + g, gear_keys[g]);
    SDL_SetJoystickVirtualButton(sh.virtual_js, 18, gear_keys[0]);
}

void EnsureVirtual(Shared& sh) {
    const bool want = larecomp::settings::wheel_virtual.Get() != "off";
    if (want && !sh.virtual_js) {
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_WHEEL;
        desc.vendor_id = 0x1209;   // pid.codes test range; not a real product
        desc.product_id = 0x0001;
        desc.naxes = 4;
        desc.nbuttons = 20;
        desc.nhats = 1;
        desc.name = "larecomp virtual wheel";
        sh.virtual_id = SDL_AttachVirtualJoystick(&desc);
        if (sh.virtual_id == 0) {
            LARECOMP_APP_WARN("[wheel] could not attach the virtual wheel: {}", SDL_GetError());
        } else {
            sh.virtual_js = SDL_OpenJoystick(sh.virtual_id);
            // Put the pedals at rest before anyone reads the device: a fresh virtual joystick
            // reads 0 on every axis.
            FeedVirtual(sh);
            SDL_UpdateJoysticks();
            LARECOMP_APP_INFO("[wheel] wheel_virtual={}: virtual wheel attached (id {})",
                              larecomp::settings::wheel_virtual.Get(), sh.virtual_id);
        }
    } else if (!want && sh.virtual_js) {
        if (sh.have_dev && sh.dev.js == sh.virtual_js) CloseDevice(sh);
        SDL_CloseJoystick(sh.virtual_js);
        SDL_DetachVirtualJoystick(sh.virtual_id);
        sh.virtual_js = nullptr;
        sh.virtual_id = 0;
    }
}

// Re-reads the profile when wheel_profiles.ini changes under an open wheel (a tester editing it, or the
// setup writing it), keeping the rest positions read when the wheel was opened.
void MaybeReloadProfile(Shared& sh) {
    if (!sh.have_dev) return;
    std::error_code ec;
    const auto t = std::filesystem::last_write_time("wheel_profiles.ini", ec);
    if (ec || t == sh.ini_time) return;
    sh.ini_time = t;
    CloseExtras(sh);  // opened again by the next scan, as the new profile names them
    sh.last_scan = Clock::time_point{};
    sh.dev.prof = LoadProfile(sh.dev.vid, sh.dev.pid);
    sh.dev.seen.fill(INT_MIN);
    ResolveAxes(sh.dev);
    WriteReport(sh.dev, sh.dev.id);
    LARECOMP_APP_INFO("[wheel] wheel_profiles.ini changed: profile reloaded ({}) steer={} throttle={} brake={} "
                      "clutch={}", sh.dev.prof.origin, sh.dev.prof.steer_axis, sh.dev.throttle, sh.dev.brake,
                      sh.dev.clutch);
}

// Every joystick SDL sees, for the tester: written to wheel_devices.txt when the set changes. A joystick that
// is not taken for a wheel is the usual reason nothing happens, and the way out (wheel_device or the setup)
// is named in the log.
void Inventory(Shared& sh, SDL_JoystickID* ids, int n) {
    std::string text;
    int candidates = 0;
    for (int i = 0; i < n; ++i) {
        const SDL_JoystickID id = ids[i];
        const char* nm = SDL_GetJoystickNameForID(id);
        const uint16_t vid = SDL_GetJoystickVendorForID(id);
        const uint16_t pid = SDL_GetJoystickProductForID(id);
        const bool virt = SDL_IsJoystickVirtual(id);
        char line[256];
        std::snprintf(line, sizeof(line), "%s  %s:%s  sdl type %d  %s%s\n", nm ? nm : "(unnamed)", Hex4(vid).c_str(),
                      Hex4(pid).c_str(), int(SDL_GetJoystickTypeForID(id)), virt ? "virtual " : "",
                      (SDL_GetJoystickTypeForID(id) == SDL_JOYSTICK_TYPE_WHEEL || KnownWheel(vid, pid)) ? "[wheel]" : "");
        text += line;
        if (!virt && !(SDL_GetJoystickTypeForID(id) == SDL_JOYSTICK_TYPE_WHEEL || KnownWheel(vid, pid))) ++candidates;
    }
    if (text == sh.inventory) return;
    sh.inventory = text;
    std::ofstream out("wheel_devices.txt");
    if (out) {
        out << "Joysticks SDL sees (one per line: name, vendor:product, SDL type, [wheel] when taken for a wheel).\n"
               "To use one that is not marked, set wheel_device to part of its name or to vendor:product, or run\n"
               "the setup (--wheel_learn=true).\n\n"
            << text;
    }
    LARECOMP_APP_INFO("[wheel] joysticks seen: {} (see wheel_devices.txt)", n);
    if (n > 0 && candidates == n && !sh.have_dev) {  // joysticks, none of them taken for a wheel
        LARECOMP_APP_INFO("[wheel] none of them is taken for a wheel: if one is, set wheel_device to part of its name "
                          "or to vendor:product, or run the setup with --wheel_learn=true");
    }
}

// A wheel can be listed as several joysticks with the same ids (a Fanatec shows up twice) and only one of them
// is fed. The paths differ, so they are logged; the one that reads something is the one to use.
bool JoystickLive(SDL_JoystickID id) {
    SDL_Joystick* js = SDL_OpenJoystick(id);
    if (!js) return false;
    const int na = SDL_GetNumJoystickAxes(js), nb = SDL_GetNumJoystickButtons(js), nh = SDL_GetNumJoystickHats(js);
    SettleAxes(js, na, 500);
    bool live = false;
    for (int i = 0; i < na && !live; ++i) live = SDL_GetJoystickAxis(js, i) != 0;
    for (int i = 0; i < nb && !live; ++i) live = SDL_GetJoystickButton(js, i);
    for (int i = 0; i < nh && !live; ++i) live = SDL_GetJoystickHat(js, i) != 0;
    SDL_CloseJoystick(js);
    return live;
}

SDL_JoystickID PickTwin(Shared& sh, const SDL_JoystickID* ids, int n, SDL_JoystickID first) {
    const uint16_t vid = SDL_GetJoystickVendorForID(first), pid = SDL_GetJoystickProductForID(first);
    std::vector<SDL_JoystickID> twins;
    for (int i = 0; i < n; ++i) {
        if (SDL_IsJoystickVirtual(ids[i])) continue;
        if (SDL_GetJoystickVendorForID(ids[i]) == vid && SDL_GetJoystickProductForID(ids[i]) == pid) twins.push_back(ids[i]);
    }
    if (twins.size() < 2) return first;
    if (const auto it = g_fed_twin.find(VidPid(first)); it != g_fed_twin.end()) {
        for (SDL_JoystickID t : twins) {
            if (TwinKey(t) != it->second) continue;
            LARECOMP_APP_INFO("[wheel] {}:{}: joystick {} is the one that sent before", Hex4(vid), Hex4(pid), t);
            return t;
        }
    }
    SDL_JoystickID pick = 0;
    for (SDL_JoystickID t : twins) {
        const char* path = SDL_GetJoystickPathForID(t);
        const bool live = JoystickLive(t);
        LARECOMP_APP_INFO("[wheel] {}:{} joystick {} path '{}': {}", Hex4(vid), Hex4(pid), t, path ? path : "?",
                          live ? "reads data" : "reads nothing");
        if (live && !pick) pick = t;
    }
    return pick ? pick : first;
}

// Opens the profile's other devices as they are found.
void ScanExtras(Shared& sh, const SDL_JoystickID* ids, int n) {
    Device& d = sh.dev;
    DropGoneExtras(sh);
    for (Extra& x : d.extra) KeepTwins(x.twins, x.id, ids, n);
    for (const multi::Id& want : d.prof.other.Devices()) {
        if (FindExtra(d, want)) continue;
        std::vector<SDL_JoystickID> found;
        for (int i = 0; i < n; ++i) {
            if (ids[i] == d.id || (SDL_IsJoystickVirtual(ids[i]) && !d.virt)) continue;
            if (SDL_GetJoystickVendorForID(ids[i]) == want.vid && SDL_GetJoystickProductForID(ids[i]) == want.pid) {
                found.push_back(ids[i]);
            }
        }
        const std::string key = multi::Format(want);
        if (found.empty()) {
            if (sh.missing.insert(key).second) {
                LARECOMP_APP_WARN("[wheel] the profile takes controls from {}, which is not connected: its pedals and "
                                  "buttons are released until it is", key);
            }
            continue;
        }
        const SDL_JoystickID pick = PickTwin(sh, ids, n, found[0]);  // listed twice: the one that sends
        Extra x = OpenExtra(pick);
        if (!x.js) continue;
        KeepTwins(x.twins, x.id, ids, n);
        LARECOMP_APP_INFO("[wheel] opened '{}' {} for the profile's other controls: axes={} buttons={} hats={}", x.name,
                          key, x.naxes, x.nbuttons, x.nhats);
        sh.missing.erase(key);
        d.extra.push_back(std::move(x));
        RebaseUse(d, want);
    }
}

// Reads the other devices each tick. One that SDL gets nothing from is tried through DirectInput, like the wheel.
void ReadExtra(Extra& x, Clock::time_point now) {
    if (x.di) {
        dinput::Poll(x.di);
    } else if (const int t = FedTwin(x.js, x.twins); t >= 0) {
        LARECOMP_APP_INFO("[wheel] '{}' is listed twice and the other one sends: reading that one", x.name);
        std::swap(x.js, x.twins[size_t(t)]);
        x.id = SDL_GetJoystickID(x.js);
        Count(x);  // the two need not be alike
    }
    if (!x.di) RememberFed(x.js, x.twins);
    x.state.Feed(x);
    bool all_zero = true;
    for (int i = 0; i < x.naxes && all_zero; ++i) all_zero = x.Axis(i) == 0;
    for (int i = 0; i < x.nbuttons && all_zero; ++i) all_zero = !x.Button(i);
    if (!all_zero) {
        x.zero_since = {};
        x.di_sends = 0;
        return;
    }
    if (x.zero_since.time_since_epoch().count() == 0) x.zero_since = now;
    if (!x.di_tried && now - x.zero_since > std::chrono::seconds(2) && !HasEqualOther(x.js)) {
        x.di_tried = true;
        x.di_wait = dinput::Open(x.ids.vid, x.ids.pid);
    }
    if (x.di_wait) {  // kept until something comes: a wheel held straight may send exactly zero
        if (DirectInputSends(x.js, x.di_wait, x.di_sends)) {
            x.di = x.di_wait;
            x.di_wait = nullptr;
            LARECOMP_APP_WARN("[wheel] SDL reads nothing from '{}' but DirectInput does: reading it through "
                              "DirectInput from now on", x.name);
        }
    }
}

void TickExtras(Shared& sh, Clock::time_point now) {
    DropGoneExtras(sh);
    for (Extra& x : sh.dev.extra) ReadExtra(x, now);
}

// A device the setup saved as the wheel. With `auto` it wins over any other, whatever SDL calls it: one made by a
// mapping tool is of no known type, and the real wheel behind it may be listed as well.
bool SetUpAsWheel(SDL_JoystickID id) {
    if (SDL_IsJoystickVirtual(id) || SDL_GetJoystickTypeForID(id) == SDL_JOYSTICK_TYPE_GAMEPAD) return false;
    return LoadProfile(SDL_GetJoystickVendorForID(id), SDL_GetJoystickProductForID(id)).has_steering;
}

// The wheel in use sends nothing and its twin does: the wheel is opened again on the twin, whose rests say which
// axes are pedals.
void FollowTwin(Shared& sh) {
    const int t = FedTwin(sh.dev.js, sh.dev.twins);
    if (t < 0) return;
    SDL_Joystick* js = sh.dev.twins[size_t(t)];
    const SDL_JoystickID id = SDL_GetJoystickID(js);
    LARECOMP_APP_INFO("[wheel] '{}' is listed twice and the other one sends: using joystick {}", sh.dev.name, id);
    sh.dev.twins.erase(sh.dev.twins.begin() + t);
    CloseDevice(sh);
    sh.input_dead = false;
    sh.zero_since = {};
    OpenDevice(sh, id, false);  // while `js` is still open, so that what it has read stays
    SDL_CloseJoystick(js);
    sh.last_scan = {};  // the profile's other devices and the twins again
}

// Scans about once a second; opens the wanted wheel, drops a gone one.
void Scan(Shared& sh) {
    EnsureVirtual(sh);
    MaybeReloadProfile(sh);
    if (sh.have_dev && !SDL_JoystickConnected(sh.dev.js)) CloseDevice(sh);
    const std::string want = larecomp::settings::wheel_device.Get();
    if (sh.have_dev && Lower(want) == "off") CloseDevice(sh);

    int n = 0;
    SDL_JoystickID* ids = SDL_GetJoysticks(&n);
    if (!ids) return;
    Inventory(sh, ids, n);
    // The wheel in use was never set up and one that was has appeared (made after the game started): that one.
    if (sh.have_dev && !sh.dev.virt && !sh.dev.prof.has_steering && Lower(want) == "auto") {
        for (int i = 0; i < n; ++i) {
            const multi::Id other{SDL_GetJoystickVendorForID(ids[i]), SDL_GetJoystickProductForID(ids[i])};
            if (other == multi::Id{sh.dev.vid, sh.dev.pid} || !SetUpAsWheel(ids[i])) continue;
            CloseDevice(sh);
            break;
        }
    }
    if (!sh.have_dev && Lower(want) != "off") {
        // Devices that a connected wheel's profile takes pedals or buttons from are not opened as the wheel,
        // even when SDL calls them one.
        std::vector<multi::Id> helpers;
        for (int i = 0; i < n; ++i) {
            const multi::Id own{SDL_GetJoystickVendorForID(ids[i]), SDL_GetJoystickProductForID(ids[i])};
            const Profile prof = LoadProfile(own.vid, own.pid);
            if (!prof.has_steering) continue;
            for (const multi::Id& h : prof.other.Devices()) {
                if (!(h == own)) helpers.push_back(h);
            }
        }
        // Those the setup saved go first.
        std::vector<SDL_JoystickID> order(ids, ids + n);
        if (Lower(want) == "auto") std::stable_partition(order.begin(), order.end(), SetUpAsWheel);
        for (int i = 0; i < n && !sh.have_dev; ++i) {
            const SDL_JoystickID id = order[size_t(i)];
            const char* nm = SDL_GetJoystickNameForID(id);
            const uint16_t vid = SDL_GetJoystickVendorForID(id);
            const uint16_t pid = SDL_GetJoystickProductForID(id);
            const bool virt = SDL_IsJoystickVirtual(id);
            // A virtual wheel is only ours when asked for; a virtual pad some other tool made is
            // not a wheel.
            if (virt && id != sh.virtual_id) continue;
            if (Lower(want) == "auto" && std::find(helpers.begin(), helpers.end(), multi::Id{vid, pid}) != helpers.end() &&
                !LoadProfile(vid, pid).has_steering) {
                continue;
            }
            if (id == sh.virtual_id || MatchesWheelDevice(id, want, vid, pid, nm)) {
                OpenDevice(sh, virt ? id : PickTwin(sh, ids, n, id), virt);
            }
        }
    }
    if (sh.have_dev) {
        KeepTwins(sh.dev.twins, sh.dev.id, ids, n);
        ScanExtras(sh, ids, n);
    }
    SDL_free(ids);
}

// ---------------------------------------------------------------------------
// Reading the wheel
// ---------------------------------------------------------------------------

// A pedal of the wheel itself (multi::PedalValue).
float Pedal(Device& d, int slot, int axis, bool invert) {
    if (axis < 0 || axis >= d.naxes) return 0.0f;
    const Profile& p = d.prof;
    return multi::PedalValue(Ax(d, axis), p.pedal_rest[slot], d.rest[size_t(axis)], p.pedal_full[slot], invert,
                             larecomp::settings::wheel_pedal_autorange.Get(), d.seen[size_t(axis)]);
}

// Whether a pedal's axis has sent anything yet, on the wheel or on a device of its own. Until it has, what it reads is
// no rest of its own.
bool PedalHeard(Device& d, int slot, int axis) {
    const multi::OtherAxis& other = d.prof.other.pedal[size_t(slot)];
    if (other.Set()) {
        const Extra* x = FindExtra(d, other.dev);
        return x && other.axis >= 0 && other.axis < multi::kAxes && x->state.heard[size_t(other.axis)];
    }
    if (axis < 0 || axis >= d.naxes) return false;
    if (std::abs(Ax(d, axis)) > multi::kUnread) d.pedal_heard[slot] = true;
    return d.pedal_heard[slot];
}

// Adds what the profile takes from other devices. A device that is not connected adds nothing.
void ReadOthers(Device& d, WheelFrame& f) {
    const multi::Others& o = d.prof.other;
    const bool autorange = larecomp::settings::wheel_pedal_autorange.Get();
    const multi::OtherAxis& gas = o.pedal[0];
    if (d.prof.combined_pedals && gas.Set()) {
        Extra* x = FindExtra(d, gas.dev);
        multi::ReadState none;
        multi::OtherCombined(x ? x->state : none, x, gas, d.prof.invert_throttle, f.throttle, f.brake);
    } else {
        if (gas.Set()) {
            Extra* x = FindExtra(d, gas.dev);
            multi::ReadState none;
            f.throttle = multi::OtherPedal(x ? x->state : none, x, gas, d.prof.invert_throttle, autorange);
        }
        const multi::OtherAxis& brake = o.pedal[1];
        if (brake.Set()) {
            Extra* x = FindExtra(d, brake.dev);
            multi::ReadState none;
            f.brake = multi::OtherPedal(x ? x->state : none, x, brake, d.prof.invert_brake, autorange);
        }
    }
    for (const multi::OtherButton& b : o.buttons) {
        const Extra* x = FindExtra(d, b.dev);
        if (x && b.button < x->nbuttons && x->Button(b.button)) f.buttons |= ButtonByName(b.action);
    }
    for (int g = 0; g < 8 && f.shifter == kNoGear; ++g) {
        const multi::OtherGear& gear = o.gear[size_t(g)];
        const Extra* x = gear.Set() ? FindExtra(d, gear.dev) : nullptr;
        if (x && gear.button < x->nbuttons && x->Button(gear.button)) f.shifter = g == 0 ? -1 : g;
    }
    if (d.prof.hat_dpad) {
        // A rim on its own plug carries the D-pad.
        for (const Extra& x : d.extra) {
            if (x.nhats <= 0) continue;
            const int h = x.Hat(0);
            if (h & SDL_HAT_UP) f.buttons |= kDpadUp;
            if (h & SDL_HAT_DOWN) f.buttons |= kDpadDown;
            if (h & SDL_HAT_LEFT) f.buttons |= kDpadLeft;
            if (h & SDL_HAT_RIGHT) f.buttons |= kDpadRight;
        }
    }
}

WheelFrame ReadFrame(Device& d) {
    WheelFrame f;
    // Steering: raw -1..1 over the wheel's own range, rescaled to the game's.
    if (d.prof.steer_axis >= 0 && d.prof.steer_axis < d.naxes) {
        float s = float(Ax(d, d.prof.steer_axis) - d.prof.steer_center) / 32767.0f;
        if (d.prof.invert_steer) s = -s;
        const double dev = std::max(30, d.prof.device_range > 0 ? d.prof.device_range : larecomp::settings::wheel_device_range.Get());
        const double game = std::max(30, larecomp::settings::wheel_game_range.Get());
        f.pos_raw = std::clamp(s, -1.0f, 1.0f);
        s = float(std::clamp(double(s) * dev / game, -1.0, 1.0));
        f.pos = s;
        const float dz = float(std::clamp(larecomp::settings::wheel_steer_deadzone.Get(), 0.0, 0.3));
        const float a = std::fabs(s);
        float m = a <= dz ? 0.0f : (a - dz) / (1.0f - dz);
        const float gamma = float(std::clamp(larecomp::settings::wheel_steer_gamma.Get(), 0.2, 4.0));
        if (gamma != 1.0f) m = std::pow(m, gamma);
        f.steer = s < 0 ? -m : m;
    }
    if (d.prof.combined_pedals && d.throttle >= 0) {
        const int v = Ax(d, d.throttle);
        const int r = d.prof.pedal_rest[0] != INT_MIN ? d.prof.pedal_rest[0] : d.rest[size_t(d.throttle)];
        f.throttle = v > r ? std::clamp(float(v - r) / float(32767 - r), 0.0f, 1.0f) : 0.0f;
        f.brake = v < r ? std::clamp(float(r - v) / float(r + 32768), 0.0f, 1.0f) : 0.0f;
        if (d.prof.invert_throttle) std::swap(f.throttle, f.brake);
    } else {
        f.throttle = Pedal(d, 0, d.throttle, d.prof.invert_throttle);
        f.brake = Pedal(d, 1, d.brake, d.prof.invert_brake);
    }
    for (int i = 0; i < d.nbuttons; ++i) {
        if (Bt(d, i)) f.buttons |= d.prof.button[size_t(i)];
    }
    for (int g = 0; g < 8; ++g) {
        const int b = d.prof.gear_button[size_t(g)];
        if (b >= 0 && b < d.nbuttons && Bt(d, b)) {
            f.shifter = g == 0 ? -1 : g;
            break;
        }
    }
    if (d.prof.hat_dpad && d.nhats > 0) {
        const Uint8 h = Ht(d, 0);
        if (h & SDL_HAT_UP) f.buttons |= kDpadUp;
        if (h & SDL_HAT_DOWN) f.buttons |= kDpadDown;
        if (h & SDL_HAT_LEFT) f.buttons |= kDpadLeft;
        if (h & SDL_HAT_RIGHT) f.buttons |= kDpadRight;
    }
    ReadOthers(d, f);
    if (!d.prof.combined_pedals) {
        if (PedalHeard(d, 0, d.throttle)) f.throttle = d.pedal_zero[0].Apply(f.throttle);
        if (PedalHeard(d, 1, d.brake)) f.brake = d.pedal_zero[1].Apply(f.brake);
    }
    return f;
}

// ---------------------------------------------------------------------------
// Only the centre again (wheel_set_center)
// ---------------------------------------------------------------------------

// Writes where the steering is now as straight ahead, leaving the rest of the wheel's section as it is.
void SetCentre(Shared& sh) {
    larecomp::cvar::SetFlagByName("wheel_set_center", "false");
    if (!sh.have_dev || sh.input_dead || sh.dev.prof.steer_axis < 0 || sh.dev.prof.steer_axis >= sh.dev.naxes) {
        LARECOMP_APP_WARN("[wheel] centre not set: no wheel is being read");
        return;
    }
    const int v = Ax(sh.dev, sh.dev.prof.steer_axis);
    if (std::abs(v) > 16000) {
        LARECOMP_APP_WARN("[wheel] centre not set: the wheel is turned far to one side (raw {}). Hold it straight and "
                          "try again.", v);
        return;
    }
    std::string text;
    if (!file::Read("wheel_profiles.ini", text) ||
        !file::Replace("wheel_profiles.ini", text,
                       multi::SetKey(text, Hex4(sh.dev.vid) + ":" + Hex4(sh.dev.pid), "steer_center", std::to_string(v)))) {
        LARECOMP_APP_WARN("[wheel] centre not set: wheel_profiles.ini cannot be written");
        return;
    }
    LARECOMP_APP_INFO("[wheel] centre set: steer_center = {} for {}:{}", v, Hex4(sh.dev.vid), Hex4(sh.dev.pid));
}

// ---------------------------------------------------------------------------
// First run for a wheel
// ---------------------------------------------------------------------------

bool ProfileSectionExists(uint16_t vid, uint16_t pid) {
    std::ifstream in("wheel_profiles.ini");
    if (!in) return false;
    const std::string want = "[" + Hex4(vid) + ":" + Hex4(pid) + "]";
    std::string line;
    while (std::getline(in, line)) {
        if (Lower(Trim(line)) == want) return true;
    }
    return false;
}

// A wheel with no profile gets one question, once: set it up now? The setup window asks it. "Not now" leaves a
// marker section so it is not asked again (the section holds no values, so the generic profile still applies).
void OfferSetup(Shared& sh) {
    if (!sh.have_dev || !sh.dev.at_start || !larecomp::settings::wheel_auto_setup.Get() || larecomp::settings::wheel_learn.Get()) return;
    const std::string key = Hex4(sh.dev.vid) + ":" + Hex4(sh.dev.pid);
    if (sh.offered == key) return;
    sh.offered = key;
    if (ProfileSectionExists(sh.dev.vid, sh.dev.pid)) return;
    LARECOMP_APP_INFO("[wheel] first run for '{}' ({}): no profile yet, offering the setup", sh.dev.name, key);
    OpenSetup(true);
}

// ---------------------------------------------------------------------------
// The setup window's side on this thread (the steps: wheel_setup_core.h)
// ---------------------------------------------------------------------------

// Rewrites wheel_profiles.ini with what `change` makes of it, keeping the old one in the .bak.
bool ChangeIni(const std::function<std::string(const std::string&)>& change) {
    std::string old;
    if (file::Read("wheel_profiles.ini", old) && file::Replace("wheel_profiles.ini", old, change(old))) return true;
    LARECOMP_APP_WARN("[wheel-setup] wheel_profiles.ini cannot be written");
    return false;
}

// Every joystick once, for the setup. Gamepads are left out, so the one that works the window is not taken for a
// pedal; one the setup was run on, or that is a wheel, stays.
void ScanSticks(Shared& sh, Clock::time_point now) {
    for (size_t i = 0; i < sh.sticks.size();) {
        if (SDL_JoystickConnected(sh.sticks[i].js)) {
            ++i;
            continue;
        }
        CloseExtra(sh.sticks[i]);
        sh.sticks.erase(sh.sticks.begin() + std::ptrdiff_t(i));
    }
    if (sh.stick_scan.time_since_epoch().count() != 0 && now - sh.stick_scan < std::chrono::seconds(1)) return;
    sh.stick_scan = now;
    EnsureVirtual(sh);
    int n = 0;
    SDL_JoystickID* ids = SDL_GetJoysticks(&n);
    if (!ids) return;
    for (int i = 0; i < n; ++i) {
        const SDL_JoystickID id = ids[i];
        const bool virt = SDL_IsJoystickVirtual(id);
        if (virt && id != sh.virtual_id) continue;
        const multi::Id own{SDL_GetJoystickVendorForID(id), SDL_GetJoystickProductForID(id)};
        bool have = false;
        for (Extra& x : sh.sticks) {
            if (!(x.ids == own)) continue;
            have = true;
            KeepTwins(x.twins, x.id, ids, n);
        }
        if (have) continue;
        if (!virt && SDL_IsGamepad(id) &&
            !MatchesWheelDevice(id, larecomp::settings::wheel_device.Get(), own.vid, own.pid, SDL_GetJoystickNameForID(id))) {
            continue;
        }
        Extra x = OpenExtra(virt ? id : PickTwin(sh, ids, n, id));
        if (!x.js) continue;
        KeepTwins(x.twins, x.id, ids, n);
        LARECOMP_APP_INFO("[wheel-setup] listening to '{}' {} (axes={} buttons={})", x.name, multi::Format(x.ids),
                          x.naxes, x.nbuttons);
        sh.sticks.push_back(std::move(x));
    }
    SDL_free(ids);
}

std::vector<setup::Device> SetupDevices(const Shared& sh) {
    std::vector<setup::Device> out;
    for (const Extra& x : sh.sticks) out.push_back({&x, x.ids, x.name});
    return out;
}

// The connected device the setup was run on before, if any.
const Extra* ProfiledStick(const Shared& sh, Profile& prof) {
    for (const Extra& x : sh.sticks) {
        prof = LoadProfile(x.ids.vid, x.ids.pid);
        if (prof.has_steering) return &x;
    }
    return nullptr;
}

void BeginSetup(Shared& sh) {
    if (sh.have_dev) CloseDevice(sh);  // and its force feedback
    {
        std::lock_guard<std::mutex> l(sh.snap_mutex);
        sh.snap_present = false;
        sh.any_wheel.store(false, std::memory_order_relaxed);
        sh.steer_sample_ns.store(0, std::memory_order_release);
    }
    sh.setup_running = true;
    sh.lever_moved = false;
    sh.stick_scan = {};
    sh.stick_start.clear();
    ScanSticks(sh, Clock::now());
    for (const Extra& x : sh.sticks) SettleAxes(x.js, x.naxes, 500);
    Profile prof;
    const Extra* known = ProfiledStick(sh, prof);
    if (sh.setup_ask.exchange(false)) sh.machine.Ask();
    else if (known) sh.machine.Open(true, known->ids, prof.steer_axis, prof.device_range);
    else sh.machine.Open(false);
}

// False when Save could not write the file: the window stays open.
bool EndSetup(Shared& sh) {
    const setup::Draft& draft = sh.machine.draft();
    if (sh.machine.saved() && !draft.wheel.Empty()) {
        std::string name = "wheel";
        for (const Extra& x : sh.sticks) {
            if (x.ids == draft.wheel) name = x.name;
        }
        const bool written = ChangeIni([&](const std::string& old) {
            return setup::Apply(old, multi::Format(draft.wheel), draft, sh.machine.mode(), name);
        });
        if (!written) {
            sh.machine.SaveFailed();
            return false;
        }
        sh.setup_finished = multi::Format(draft.wheel);
        LARECOMP_APP_INFO("[wheel-setup] saved [{}] to wheel_profiles.ini", multi::Format(draft.wheel));
    } else if (sh.machine.declined() && !sh.offered.empty()) {
        if (ChangeIni([&](const std::string& old) { return multi::SetKey(old, sh.offered, "setup", "declined"); })) {
            LARECOMP_APP_INFO("[wheel] setup declined; it will not be asked again for {}", sh.offered);
        }
    } else {
        LARECOMP_APP_INFO("[wheel-setup] closed, nothing saved");
    }
    if (sh.have_dev) CloseDevice(sh);
    for (Extra& x : sh.sticks) CloseExtra(x);
    sh.sticks.clear();
    sh.setup_running = false;
    sh.last_scan = Clock::time_point{};
    sh.setup_open.store(false);
    return true;
}

// What the window draws: every axis that has done something, named by what it was found to be.
void FillBars(Shared& sh, bool every_axis, SetupView& v) {
    const setup::Draft& draft = sh.machine.draft();
    static const char* pedal_names[3] = {"Accelerator", "Brake", "Clutch"};
    for (const Extra& x : sh.sticks) {
        auto [it, fresh] = sh.stick_start.try_emplace(x.id);
        for (int a = 0; a < x.naxes; ++a) {
            const int raw = x.Axis(a);
            if (fresh) it->second[size_t(a)] = raw;
            SetupBar bar;
            if (draft.wheel == x.ids && draft.steer_axis == a) {
                bar = {"Steering", float(raw - draft.steer_center) / 32767.0f * (draft.invert_steer ? -1.0f : 1.0f), true};
            } else {
                int slot = -1;
                for (int i = 0; i < 3; ++i) {
                    if (draft.pedal[size_t(i)].Set() && draft.pedal[size_t(i)].dev == x.ids && draft.pedal[size_t(i)].axis == a) slot = i;
                }
                if (slot >= 0) {
                    int seen = INT_MIN;
                    const setup::Pedal& p = draft.pedal[size_t(slot)];
                    bar = {pedal_names[slot], multi::PedalValue(raw, p.rest, p.rest, p.full, false, false, seen), false};
                } else if (every_axis || std::abs(raw - it->second[size_t(a)]) > 2000) {
                    bar = {x.name + ", axis " + std::to_string(a + 1), float(raw) / 32767.0f, true};
                    if (!every_axis) it->second[size_t(a)] = INT_MIN / 2;  // stays listed
                } else {
                    continue;
                }
            }
            bar.value = std::clamp(bar.value, -1.0f, 1.0f);
            v.bars.push_back(std::move(bar));
        }
        for (int i = 0; i < x.nbuttons; ++i) {
            if (!x.Button(i)) continue;
            v.pressed += (v.pressed.empty() ? "" : ", ") + x.name + " button " + std::to_string(i + 1);
        }
    }
}

// The test page: the wheel opened and read as in the game, from the saved profile.
void FillTest(Shared& sh, Clock::time_point now, SetupView& v) {
    if (sh.last_scan.time_since_epoch().count() == 0 || now - sh.last_scan >= std::chrono::seconds(1)) {
        sh.last_scan = now;
        Scan(sh);
    }
    if (!sh.have_dev) return;
    if (sh.dev.di) dinput::Poll(sh.dev.di);
    TickExtras(sh, now);
    const WheelFrame f = ReadFrame(sh.dev);
    v.test_ready = true;
    v.wheel = sh.dev.name;
    v.steer = f.steer;
    v.throttle = f.throttle;
    v.brake = f.brake;
    static const std::pair<uint16_t, const char*> names[] = {
        {kBtnA, "A"}, {kBtnB, "B"}, {kBtnX, "X"}, {kBtnY, "Y"}, {kLb, "Shift down"}, {kRb, "Shift up"},
        {kL3, "L3"}, {kR3, "R3"}, {kStart, "Start"}, {kBack, "Back"}, {kDpadUp, "Up"}, {kDpadDown, "Down"}, {kDpadLeft, "Left"}, {kDpadRight, "Right"}};
    for (const auto& [bit, name] : names) {
        if (f.buttons & bit) v.test_buttons += (v.test_buttons.empty() ? "" : ", ") + std::string(name);
    }
    if (f.shifter != kNoGear) {
        sh.lever_moved = true;
        v.test_buttons += (v.test_buttons.empty() ? "" : ", ") + std::string("gear ") +
                          (f.shifter < 0 ? std::string("R") : std::to_string(f.shifter));
    }
}

// A page asked for by name through wheel_setup_page (debug, for pictures).
bool PreviewStep(const std::string& name, setup::Step& step) {
    static const std::pair<const char*, setup::Step> pages[] = {
        {"ask", setup::Step::kAsk},           {"nowheel", setup::Step::kNoWheel}, {"start", setup::Step::kStart},
        {"centre", setup::Step::kCentre},     {"left", setup::Step::kLeft},       {"right", setup::Step::kRight},
        {"rotation", setup::Step::kRotation}, {"throttle", setup::Step::kThrottle}, {"brake", setup::Step::kBrake},
        {"button", setup::Step::kButton},   {"gear", setup::Step::kGear},
        {"done", setup::Step::kDone},         {"test", setup::Step::kTest}};
    for (const auto& [n, s] : pages) {
        if (name == n) {
            step = s;
            return true;
        }
    }
    return false;
}

void SetupTick(Shared& sh, Clock::time_point now) {
    if (!sh.setup_running) BeginSetup(sh);
    ScanSticks(sh, now);
    for (Extra& x : sh.sticks) ReadExtra(x, now);

    std::vector<std::pair<SetupCommand, int>> commands;
    {
        std::lock_guard<std::mutex> l(sh.setup_mutex);
        commands.swap(sh.setup_commands);
    }
    const std::string page = larecomp::settings::wheel_setup_page.Get();
    setup::Step preview{};
    const bool previewing = PreviewStep(page == "spare" ? std::string("button") : page, preview);
    if (previewing && sh.machine.step() != preview && !sh.machine.closed()) sh.machine.Preview(preview, page == "spare");
    if (!previewing) sh.machine.Update(SetupDevices(sh), std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count());
    for (const auto& [command, value] : commands) {
        switch (command) {
            case SetupCommand::kNext: sh.machine.Next(); break;
            case SetupCommand::kSkip: sh.machine.Skip(); break;
            case SetupCommand::kBack: sh.machine.Back(); break;
            case SetupCommand::kCancel: sh.machine.Cancel(); break;
            case SetupCommand::kEverything: sh.machine.Choose(setup::Mode::kEverything); break;
            case SetupCommand::kCentre: sh.machine.Choose(setup::Mode::kCentre); break;
            case SetupCommand::kPedals: sh.machine.Choose(setup::Mode::kPedals); break;
            case SetupCommand::kButtons: sh.machine.Choose(setup::Mode::kButtons); break;
            case SetupCommand::kTest: sh.machine.Test(); break;
            case SetupCommand::kRotation: sh.machine.SetRotation(value); break;
            case SetupCommand::kDrawn:
                sh.machine.Drawn();
                LARECOMP_APP_INFO("[wheel-setup] the window is on screen");
                break;
        }
    }
    if (sh.machine.step() != setup::Step::kTest && sh.have_dev) {
        CloseDevice(sh);
        sh.last_scan = Clock::time_point{};
    }

    SetupView v;
    v.step = sh.machine.step();
    v.text = sh.machine.Text();
    v.note = sh.machine.Note();
    v.hint = sh.machine.Hint();
    v.cursor = sh.machine.Cursor();
    v.can = sh.machine.Can();
    v.rotation = sh.machine.draft().rotation;
    v.default_rotation = larecomp::settings::wheel_device_range.Get();
    for (const Extra& x : sh.sticks) {
        if (x.ids == sh.machine.draft().wheel) v.wheel = x.name;
    }
    if (v.step == setup::Step::kTest) {
        // A wheel pulled out while this window is open keeps no line from before.
        bool connected = false;
        for (const Extra& x : sh.sticks) connected = connected || (x.js && SDL_GetJoystickID(x.js) == sh.ffb_id);
        v.ffb = ffb::ReportText(connected ? ffb::LastReport() : ffb::Report::kNotStarted,
                                larecomp::settings::wheel_ffb.Get(), larecomp::settings::wheel_ffb_strength.Get(),
                                larecomp::settings::wheel_ffb_centering.Get());
        FillTest(sh, now, v);
    } else {
        FillBars(sh, previewing, v);
    }
    for (const setup::Press& gear : sh.machine.draft().gear) sh.lever_moved = sh.lever_moved || gear.Set();
    if (setup::TellManual(v.step, sh.lever_moved, sh.transmission.load(std::memory_order_relaxed))) {
        v.shifter = setup::kShifterNeedsManual;
    }
    if (previewing) {  // the longest of each line, to see that it fits
        if (v.step == setup::Step::kGear || v.step == setup::Step::kTest) v.shifter = setup::kShifterNeedsManual;
        if (v.step == setup::Step::kTest) v.ffb = ffb::ReportText(ffb::Report::kCentringOnly, true);
    }
    bool over = sh.machine.closed();
    if (over && !EndSetup(sh)) {
        over = false;
        v.step = sh.machine.step();
        v.text = sh.machine.Text();
        v.note = sh.machine.Note();
        v.can = sh.machine.Can();
    }
    std::lock_guard<std::mutex> l(sh.setup_mutex);
    sh.setup_view = over ? SetupView{} : std::move(v);
}

// ---------------------------------------------------------------------------
// The wheel thread
// ---------------------------------------------------------------------------

bool WantSdl() {
    return Lower(larecomp::settings::wheel_device.Get()) != "off" || larecomp::settings::wheel_virtual.Get() != "off" ||
           larecomp::settings::wheel_learn.Get() || S().setup_open.load();
}

void WheelThread() {
    Shared& sh = S();
    // Is this executable's SDL the SDK's? (mc_engine/input/sdl_instance.h.) On the 0.10 line on Windows it is
    // not: the window, the pump and the SDK's SDL input driver belong to the copy inside rexruntime.dll, and
    // this copy is a second one nobody else touches. Then this thread starts and polls ITS OWN copy
    // deliberately, and never asks about or pushes events into the SDK's side (it cannot reach it).
    const std::string backend = larecomp::cvar::GetFlagByName("input_backend");
    const bool one_sdl = sdlinst::OneSdl(backend);
    // With two SDLs this copy has to stay away from every pad the SDK's copy owns: only DirectInput devices
    // are enumerated, the HID drivers that would open a pad a second time are off. With one SDL the driver
    // needs HIDAPI for the Xbox One, DualShock and Switch pads and shares this very SDL, so nothing is turned
    // off (what Linux and the 0.11 line run).
    sdlinst::ApplyOwnCopyHints(backend);
    LARECOMP_APP_INFO("[wheel] SDL: {}", sdlinst::DescribeOwnCopy(backend));

    // The SDK driver's gamepad layer, when it is this very SDL; with two SDLs there is nothing to ask.
    const auto sdk_gamepad_layer_up = [one_sdl] { return one_sdl && SDL_WasInit(SDL_INIT_GAMEPAD) != 0; };

    while (true) {
        if (!WantSdl()) {
            if (sh.sdl_up) {
                if (sh.have_dev) CloseDevice(sh);
                EnsureVirtual(sh);
                SDL_QuitSubSystem(SDL_INIT_JOYSTICK);
                sh.sdl_up = false;
                std::lock_guard<std::mutex> l(sh.snap_mutex);
                sh.snap_present = false;
                sh.steer_sample_ns.store(0, std::memory_order_release);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            continue;
        }
        if (!sh.sdl_up) {
            // With the SDK's driver on SDL, its gamepad subsystem has to come up BEFORE ours: SDL only
            // posts GAMEPAD_ADDED for pads already present when the joystick layer was started by someone
            // else, so initing joystick first leaves the driver blind to every pad (seen on Linux: no
            // "OnControllerDeviceAdded" in the log, pad works in the pickers but not in the game).
            // With two SDLs there is no such wait: the SDK's gamepad layer is in the other copy, and this copy's
            // own gamepad layer is only started by a dialog (waiting for it kept the wheel layer from coming up).
            if (sdlinst::MustWaitForSdkGamepadLayer(one_sdl, sdk_gamepad_layer_up())) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }
            if (!SDL_InitSubSystem(SDL_INIT_JOYSTICK)) {
                LARECOMP_APP_WARN("[wheel] SDL joystick init failed: {}", SDL_GetError());
                std::this_thread::sleep_for(std::chrono::seconds(5));
                continue;
            }
            sh.sdl_up = true;
            sh.sdl_since = Clock::now();
            sh.last_scan = Clock::time_point{};
            sdlinst::SilenceOwnCopyEvents(backend);  // two SDLs: nothing drains this copy's queue, state is polled
            LARECOMP_APP_INFO("[wheel] SDL joystick layer up on the wheel thread");
            LARECOMP_APP_INFO("[wheel] SDL: {}", sdlinst::DescribeOwnCopy(backend));
        }

        const Clock::time_point now = Clock::now();
        if (larecomp::settings::wheel_learn.Get()) {
            larecomp::cvar::SetFlagByName("wheel_learn", "false");
            OpenSetup();
        }
        // wheel_setup_page (debug) opens the window too, so that a scene can walk through its pages.
        if (const std::string page = larecomp::settings::wheel_setup_page.Get(); page != sh.setup_page) {
            sh.setup_page = page;
            if (!page.empty()) OpenSetup();
        }
        // While the setup window is open the wheel drives nothing: the thread only serves the window.
        if (sh.setup_open.load()) {
            if (sh.virtual_js) FeedVirtual(sh);
            SDL_UpdateJoysticks();
            SetupTick(sh, now);
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }
        if (sh.virtual_js) FeedVirtual(sh);
        SDL_UpdateJoysticks();
        if (sh.last_scan.time_since_epoch().count() == 0 ||
            now - sh.last_scan >= std::chrono::seconds(1)) {
            sh.last_scan = now;
            Scan(sh);
        }
        if (sh.have_dev && !sh.dev.di && !sh.dev.virt) {
            FollowTwin(sh);
            if (sh.have_dev) RememberFed(sh.dev.js, sh.dev.twins);
        }
        if (sh.have_dev && sh.dev.di) dinput::Poll(sh.dev.di);
        if (sh.have_dev) TickExtras(sh, now);
        if (larecomp::settings::wheel_set_center.Get()) SetCentre(sh);
        if (sh.have_dev) OfferSetup(sh);
        // A wheel whose every axis, button and hat reads exactly 0 is not being read: pedals at rest sit at an
        // end of their range, never at 0. Seen on a Fanatec where SDL returned nothing for minutes, which left the
        // game with both pedals half down and the wheel claiming the controls from the gamepad.
        bool heard = true;  // the wheel reads something other than all exact zeros
        if (sh.have_dev) {
            bool all_zero = true;
            for (int i = 0; i < sh.dev.naxes && all_zero; ++i) all_zero = Ax(sh.dev, i) == 0;
            for (int i = 0; i < sh.dev.nbuttons && all_zero; ++i) all_zero = !Bt(sh.dev, i);
            for (int i = 0; i < sh.dev.nhats && all_zero; ++i) all_zero = Ht(sh.dev, i) == 0;
            heard = !all_zero;
            if (!all_zero) {
                sh.zero_since = {};
                sh.dev.di_sends = 0;
                if (sh.input_dead) {
                    sh.input_dead = false;
                    LARECOMP_APP_INFO("[wheel] the wheel's input is alive again");
                    // Some wheels send nothing until they are first touched, so this can be a start like any other.
                    // The game may have looked for controllers while the wheel was taken for silent: it looks again.
                    if (sh.dev.in_use) sh.arrivals.fetch_add(1, std::memory_order_release);
                    if (sh.ffb_released && !sh.ffb_returned) {
                        sh.ffb_returned = true;
                        sh.ffb_released = false;
                        sh.dev.ffb_opened = false;
                        LARECOMP_APP_INFO("[wheel] ffb: the wheel sends again: force feedback is opened again");
                    }
                }
            } else {
                if (sh.zero_since.time_since_epoch().count() == 0) sh.zero_since = now;
                if (!sh.dev.virt && !sh.dev.di_tried && now - sh.zero_since > std::chrono::seconds(2) &&
                    !HasEqualOther(sh.dev.js)) {
                    // SDL's DirectInput driver gets nothing: read the wheel ourselves, the same way, and log
                    // what each step returned.
                    sh.dev.di_tried = true;
                    sh.dev.di_wait = dinput::Open(sh.dev.vid, sh.dev.pid);
                }
                if (sh.dev.di_wait) {  // kept until something comes: a wheel held straight may send exactly zero
                    if (DirectInputSends(sh.dev.js, sh.dev.di_wait, sh.dev.di_sends)) {
                        sh.dev.di = sh.dev.di_wait;
                        sh.dev.di_wait = nullptr;
                        LARECOMP_APP_WARN("[wheel] SDL reads nothing from '{}' but DirectInput does: reading the "
                                          "wheel through DirectInput from now on", sh.dev.name);
                        sh.zero_since = {};
                    }
                }
                // A base with no pedals of its own (they are on another device) can rightly read all zero.
                const bool pedals_elsewhere = sh.dev.throttle < 0 && sh.dev.brake < 0 &&
                                              (sh.dev.prof.other.pedal[0].Set() || sh.dev.prof.other.pedal[1].Set());
                if (!sh.input_dead && !pedals_elsewhere && sh.zero_since.time_since_epoch().count() != 0 &&
                    now - sh.zero_since > std::chrono::seconds(2)) {
                    sh.input_dead = true;
                    LARECOMP_APP_WARN(
                        "[wheel] every axis and button of '{}' has read exactly 0 for 2 s: SDL is not getting "
                        "the wheel's state, so the wheel is ignored and the gamepad drives until it is. If it does not "
                        "come back, start with --wheel_ffb=false (force feedback holds the wheel exclusively) and "
                        "send the log.", sh.dev.name);
                    if (!sh.dev.virt && !sh.ffb_released && sh.dev.ffb_opened) {
                        sh.ffb_released = true;
                        LARECOMP_APP_WARN("[wheel] ffb: releasing the force-feedback handle to see if it was starving "
                                          "the input{}", sh.ffb_returned ? "; force feedback stays off for this session"
                                                                          : " until the wheel sends");
                        ffb::DeviceClosing();
                        ffb::NoteReleased();
                    }
                }
            }
        } else {
            sh.zero_since = {};
            sh.input_dead = false;
            sh.ffb_released = false;
            sh.ffb_returned = false;
        }
        const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
        if (sh.have_dev) {
            Device& d = sh.dev;
            const auto axis = [&d](int i) { return i >= 0 && i < d.naxes ? Ax(d, i) : 0; };
            use::Raw raw;
            raw.steer = axis(d.prof.steer_axis);
            raw.pedal[0] = axis(d.throttle);
            raw.pedal[1] = axis(d.brake);
            raw.pedal[2] = axis(d.clutch);
            for (int i = 0; i < d.nbuttons && i < 64; ++i) {
                if (Bt(d, i)) raw.buttons |= uint64_t(1) << i;
            }
            raw.hat = d.nhats > 0 ? Ht(d, 0) : 0;
            OtherUse(d, raw);
            const std::string mode = Lower(larecomp::settings::wheel_mode.Get());
            const bool used = use::Counts(mode, d.use.Feed(raw, now_ms), d.virt, d.setup_done);
            if (used && !d.in_use) {
                LARECOMP_APP_INFO("[wheel] '{}' is in use: the game sees a wheel now", d.name);
                sh.arrivals.fetch_add(1, std::memory_order_release);
            }
            d.in_use = used;
            bool on_the_road;
            {
                std::lock_guard<std::mutex> l(sh.tele_mutex);
                on_the_road = now - sh.tele_stamp < std::chrono::milliseconds(400);
            }
            if (!d.ffb_opened && !sh.ffb_released &&
                (use::FeedbackAtOnce(d.virt, d.setup_done, d.prof.own, KnownWheel(d.vid, d.pid)) ||
                 (used && !on_the_road && d.use.StillFor(use::kSettleMs, now_ms)))) {
                d.ffb_opened = true;
                sh.ffb_id = d.id;
                ffb::DeviceOpened(d.virt, d.vid, d.pid, SDL_GetJoystickPathForID(d.id));
            }
        }
        WheelFrame frame_now;
        {
            std::lock_guard<std::mutex> l(sh.snap_mutex);
            sh.snap_present = sh.have_dev && !sh.input_dead && sh.dev.in_use;
            sh.any_wheel.store(sh.snap_present, std::memory_order_relaxed);
            if (sh.have_dev) {
                sh.snap_frame = ReadFrame(sh.dev);
                frame_now = sh.snap_frame;
            }
            sh.snap_stamp = now;
            const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
            sh.steer_sample_ns.store(sh.snap_present ? ns : 0, std::memory_order_release);
        }
        if (sh.have_dev && larecomp::settings::wheel_trace.Get() && now - sh.trace_stamp > std::chrono::seconds(1)) {
            sh.trace_stamp = now;
            std::ostringstream o;
            o << "axes:";
            for (int i = 0; i < sh.dev.naxes; ++i) o << " " << Ax(sh.dev, i);
            o << " | buttons down:";
            for (int i = 0; i < sh.dev.nbuttons; ++i) {
                if (Bt(sh.dev, i)) o << " " << i;
            }
            o << " | hat0: " << (sh.dev.nhats > 0 ? int(Ht(sh.dev, 0)) : -1);
            char fb[160];
            std::snprintf(fb, sizeof fb, " | frame: steer %+.3f throttle %.3f brake %.3f buttons 0x%04x",
                          frame_now.steer, frame_now.throttle, frame_now.brake, unsigned(frame_now.buttons));
            LARECOMP_APP_INFO("[wheel] trace {}{} | wheel drives: {}", o.str(), fb,
                              sh.wheel_active ? "yes" : "no");
        }
        if (sh.have_dev && !sh.ffb_released) {
            ffb::TickIn in;
            in.now = now;
            in.pos = frame_now.pos;
            in.pos_raw = frame_now.pos_raw;
            {
                // Debounced: an overlay or a system dialog takes the foreground for a moment, and a pause that
                // long would drop the forces for seconds. Only a window that stays away counts as lost.
                static Clock::time_point last_focus{};
                if (WindowFocused()) last_focus = now;
                in.focused = now - last_focus < std::chrono::milliseconds(1500);
            }
            in.driving = sh.driving.load(std::memory_order_relaxed);
            in.frame = sh.frame.load(std::memory_order_relaxed);
            {
                std::lock_guard<std::mutex> l(sh.tele_mutex);
                in.speed_ms = now - sh.tele_stamp < std::chrono::milliseconds(400) ? sh.tele_speed : 0.0f;
                // Held a while longer for the nudges: a hitch in the HUD must not pass for a car that has stopped.
                in.car_moving = now - sh.tele_stamp < std::chrono::seconds(2) && sh.tele_speed > 0.5f;
            }
            in.reading = heard;
            ffb::Tick(in);
        }
        // 250 Hz with a wheel to read; with none, only the once-a-second scan has anything to do, so the
        // thread wakes once a second (it used to wake 20 times a second for every player, wheel or not). A
        // wheel plugged in is found by that scan, as before; a setting changed in the menu waits at most a
        // second to be noticed.
        if (sh.have_dev || sh.virtual_js) {
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        } else {
            for (int i = 0; i < 20 && !sh.setup_open.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
}

void EnsureThread() {
    Shared& sh = S();
    if (!sh.started.exchange(true)) {
        std::thread(WheelThread).detach();
    }
}

// ---------------------------------------------------------------------------
// Who drives (guest side)
// ---------------------------------------------------------------------------

bool PadMoved(const PadIn& p) {
    const int stick = std::max({std::abs(int(p.lx)), std::abs(int(p.ly)), std::abs(int(p.rx)),
                                std::abs(int(p.ry))});
    return stick > 11500 || p.lt > 90 || p.rt > 90 || (p.buttons & (kLb | kRb | kBtnX | kBtnY)) != 0;
}

// The latest snapshot, or false if there is no wheel or the wheel thread has gone quiet (a stale
// snapshot would hold the last pedal position forever).
bool Snapshot(WheelFrame& out) {
    Shared& sh = S();
    std::lock_guard<std::mutex> l(sh.snap_mutex);
    if (!sh.snap_present) return false;
    if (Clock::now() - sh.snap_stamp > std::chrono::milliseconds(500)) return false;
    out = sh.snap_frame;
    return true;
}

}  // namespace

void OpenSetup(bool ask) {
    Shared& sh = S();
    if (sh.setup_open.load()) return;
    {
        std::lock_guard<std::mutex> l(sh.setup_mutex);
        sh.setup_commands.clear();
        sh.setup_view = SetupView{};
    }
    sh.setup_ask.store(ask);
    sh.setup_open.store(true);
    EnsureThread();
}

bool SetupIsOpen() { return S().setup_open.load(std::memory_order_relaxed); }

void SendSetup(SetupCommand command, int value) {
    Shared& sh = S();
    std::lock_guard<std::mutex> l(sh.setup_mutex);
    sh.setup_commands.emplace_back(command, value);
}

SetupView ReadSetup() {
    Shared& sh = S();
    std::lock_guard<std::mutex> l(sh.setup_mutex);
    return sh.setup_view;
}

void EarlyInit() {
    larecomp::cvar::RegisterChangeCallback("wheel_mode", [](std::string_view, std::string_view value) {
        g_steer_wheel_allowed.store(Lower(std::string(value)) != "gamepad", std::memory_order_release);
    });
    larecomp::cvar::RegisterChangeCallback("wheel_fake", [](std::string_view, std::string_view value) {
        g_steer_fake_wheel.store(value == "pad" || value == "keys", std::memory_order_release);
    });
    g_steer_wheel_allowed.store(Lower(larecomp::settings::wheel_mode.Get()) != "gamepad", std::memory_order_release);
    const auto fake = larecomp::settings::wheel_fake.Get();
    g_steer_fake_wheel.store(fake == "pad" || fake == "keys", std::memory_order_release);
    ffb::GameStarted();  // before the wheel thread, which would act on a saved emergency stop
    EnsureThread();
}

bool WheelPresent() {
    EnsureThread();
    if (Lower(larecomp::settings::wheel_mode.Get()) == "gamepad") return false;
    WheelFrame f;
    return Snapshot(f);
}

uint32_t WheelArrivals() { return S().arrivals.load(std::memory_order_acquire); }

bool SteeringWheelPresent() {
    const bool allowed = g_steer_wheel_allowed.load(std::memory_order_acquire);
    const int64_t ns = S().steer_sample_ns.load(std::memory_order_acquire);
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
    return larecomp::keyboard_steering::FreshWheel(allowed, ns, now);
}

bool SteeringFakeWheelOn() {
    return g_steer_fake_wheel.load(std::memory_order_acquire);
}

void NoteTransmission(bool manual) { S().transmission.store(manual ? 1 : 0, std::memory_order_relaxed); }

void NoteInputFrame() {
    S().frame.fetch_add(1, std::memory_order_relaxed);
}

void NoteHudGear(int gear, float speed_ms, float forward_ms) {
    Shared& sh = S();
    std::lock_guard<std::mutex> l(sh.tele_mutex);
    // Quiet unless there is a wheel: everyone's HUD calls this, and a gear change is not news without one.
    if (gear != sh.tele_gear && sh.any_wheel.load(std::memory_order_relaxed)) {
        LARECOMP_APP_INFO("[wheel] car gear {} -> {} ({:.1f} m/s)", sh.tele_gear, gear, speed_ms);
    }
    sh.tele_gear = gear;
    sh.tele_speed = speed_ms;
    sh.tele_forward = forward_ms;
    sh.tele_stamp = Clock::now();
}

namespace {

// One poll of the H-shifter emulation. The game shifts one gear per RB (up) or LB (down) press and
// only in a Manual map, so a lever position becomes a short run of presses: the car's gear, as the
// HUD reports it, says how far there is to go, and each press is checked against it. Returns the
// button bits to add. The lever has to rest in a position for 80 ms first, so passing through
// neutral or through the gears on the way does not shift anything.
uint16_t ShifterBits(Shared& sh, const WheelFrame& f, bool manual, Clock::time_point now) {
    constexpr auto kSettle = std::chrono::milliseconds(80);
    constexpr auto kGap = std::chrono::milliseconds(60);
    constexpr auto kShiftWait = std::chrono::milliseconds(700);

    auto idle = [&]() {
        sh.sh_pulse = 0;
        sh.sh_pulses_sent = 0;
    };
    if (f.shifter == kNoGear && sh.sh_request == kNoGear && sh.sh_pulse == 0) return 0;
    int gear;
    float speed;
    bool fresh;
    {
        std::lock_guard<std::mutex> l(sh.tele_mutex);
        gear = sh.tele_gear;
        speed = sh.tele_speed;
        fresh = now - sh.tele_stamp < std::chrono::milliseconds(400);
    }
    if (f.shifter != sh.sh_request) {
        sh.sh_request = f.shifter;
        sh.sh_request_since = now;
        if (sh.sh_pulse != 1) idle();  // a press in progress is let go of below
        LARECOMP_APP_INFO("[wheel] shifter lever -> {} (car gear {}, {} transmission)",
                          f.shifter == kNoGear ? std::string("neutral")
                                               : (f.shifter < 0 ? std::string("R") : std::to_string(f.shifter)),
                          gear, manual ? "manual" : "automatic");
    }
    if (!fresh || !manual) {
        if (!sh.sh_warned && sh.sh_request != kNoGear) {
            sh.sh_warned = true;
            LARECOMP_APP_INFO("[wheel] shifter lever moved but {}; nothing is shifted",
                              !manual ? "the transmission is Automatic (pick a Manual control map)"
                                      : "the car's gear is not known (the HUD is not up)");
        }
        idle();
        return 0;
    }
    sh.sh_warned = false;

    // The game registers one shift per frame the button is down (its own debounce only applies when
    // the direction flips), and a frame at 120 fps is 8 ms: the press is exactly one input frame
    // long, then released for at least kGap and two frames.
    const uint64_t frame = sh.frame.load(std::memory_order_relaxed);
    if (sh.sh_pulse == 1) {
        // The time limit is a safety net: if frames stop counting, a press must not stay down.
        if (frame == sh.sh_press_frame && now - sh.sh_phase_since < std::chrono::milliseconds(100)) {
            return sh.sh_dir > 0 ? kRb : kLb;
        }
        sh.sh_pulse = 2;
        sh.sh_phase_since = now;
        sh.sh_release_frame = frame;
        return 0;
    }
    if (sh.sh_pulse == 2) {
        if (now - sh.sh_phase_since < kGap || frame < sh.sh_release_frame + 2) return 0;
        // Wait for the game to take the shift (the HUD gear changes), or give up and look again.
        if (gear == sh.sh_gear_at_press && now - sh.sh_phase_since < kShiftWait) return 0;
        sh.sh_pulse = 0;
    }

    if (sh.sh_request == kNoGear) {
        idle();
        return 0;
    }
    if (now - sh.sh_request_since < kSettle) return 0;
    const int want = sh.sh_request;
    if (want == gear) {
        idle();
        return 0;
    }
    // Presses made while the car was reversing may not have been taken: they do not count against the gear wanted now.
    if (sh.sh_gear_at_press < 0 && gear >= 0) {
        sh.sh_gear_at_press = gear;
        sh.sh_pulses_sent = 0;
    }
    // Reverse from speed would be a mistake the lever makes easy; the game does not forbid it.
    if (want < 0 && gear >= 0 && speed > 3.0f) return 0;
    if (sh.sh_pulses_sent >= 9) return 0;  // something refuses the shift; wait for the lever to move
    sh.sh_dir = want > gear ? 1 : -1;
    sh.sh_gear_at_press = gear;
    sh.sh_pulse = 1;
    sh.sh_press_frame = frame;
    sh.sh_phase_since = now;
    ++sh.sh_pulses_sent;
    LARECOMP_APP_INFO("[wheel] shifter: {} (gear {} -> {}), press {}", sh.sh_dir > 0 ? "up" : "down",
                      gear, want, sh.sh_pulses_sent);
    return sh.sh_dir > 0 ? kRb : kLb;
}

}  // namespace

bool WheelDrives() { return S().driving.load(std::memory_order_relaxed); }

bool PedalsFromWheel() { return S().pedals_given.load(std::memory_order_relaxed); }

bool ApplyToState(PadIn& pad, bool manual_transmission) {
    EnsureThread();
    Shared& sh = S();
    if (Lower(larecomp::settings::wheel_mode.Get()) == "gamepad") {
        sh.driving.store(false, std::memory_order_relaxed);
        sh.pedals_given.store(false, std::memory_order_relaxed);
        return false;
    }
    WheelFrame f;
    const bool present = Snapshot(f);

    std::lock_guard<std::mutex> lock(sh.policy_mutex);
    if (!present) {
        sh.was_present = false;
        sh.pedals_given.store(false, std::memory_order_relaxed);
        return false;
    }
    const std::string mode = Lower(larecomp::settings::wheel_mode.Get());
    const Clock::time_point now = Clock::now();
    const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    if (!sh.was_present) {
        // A wheel just came into use: it drives until the gamepad is moved.
        sh.was_present = true;
        sh.wheel_active = true;
        sh.last_switch = now;
        sh.handover.Switched(f.steer, f.throttle, f.brake, now_ms);
    }
    sh.handover.Feed(f.steer, f.throttle, f.brake, now_ms);
    const bool wheel_button = (f.buttons & ~kMenuMask) != 0;

    if (mode == "wheel") {
        sh.wheel_active = true;
    } else if (now - sh.last_switch > std::chrono::milliseconds(1500)) {
        if (sh.wheel_active && PadMoved(pad) && !sh.handover.Busy(now_ms) && !sh.handover.PedalDown(f.throttle, f.brake) && !wheel_button) {
            sh.wheel_active = false;
            sh.last_switch = now;
            sh.handover.Switched(f.steer, f.throttle, f.brake, now_ms);
            LARECOMP_APP_INFO("[wheel] gamepad moved: the gamepad drives");
        } else if (!sh.wheel_active && (sh.handover.Claimed(f.steer, f.throttle, f.brake) || wheel_button)) {
            sh.wheel_active = true;
            sh.last_switch = now;
            sh.handover.Switched(f.steer, f.throttle, f.brake, now_ms);
            LARECOMP_APP_INFO("[wheel] wheel moved: the wheel drives");
        }
    }
    sh.driving.store(sh.wheel_active, std::memory_order_relaxed);
    sh.pedals_given.store(sh.wheel_active, std::memory_order_relaxed);

    // Where the game takes a dead zone off an axis, give it back (wheel_cancel_game_deadzone, 0 = give nothing back).
    // Its wheel path takes none off the steering; the pedals have one there too, larger than the stick's.
    const float dz = float(std::clamp(larecomp::settings::wheel_cancel_game_deadzone.Get(), 0.0, 0.3));
    f.steer = use::Lift(f.steer, 0.0005f, use::SteeringLift(dz, pad.game_reads_wheel));
    f.throttle = dz > 0.0f ? use::PedalLift(f.throttle, pad.pedal_zone, pad.game_reads_wheel)
                           : use::Lift(f.throttle, 0.004f, 0.0f);
    f.brake = dz > 0.0f ? use::PedalLift(f.brake, pad.pedal_zone, pad.game_reads_wheel) : use::Lift(f.brake, 0.004f, 0.0f);

    uint16_t shift_bits = 0;
    if (sh.wheel_active) shift_bits = ShifterBits(sh, f, manual_transmission, now);
    {
        float forward;
        bool fresh;
        {
            std::lock_guard<std::mutex> l(sh.tele_mutex);
            forward = sh.tele_forward;
            fresh = now - sh.tele_stamp < std::chrono::milliseconds(400);
        }
        sh.lever_reverse.Apply(sh.wheel_active && manual_transmission && f.shifter < 0, fresh, forward, &f.throttle,
                               &f.brake);
    }
    if (sh.wheel_active) {
        // A wheel shows no left stick Y or right stick.
        pad.ly = pad.rx = pad.ry = 0;
        pad.lx = int16_t(std::lround(f.steer * 32767.0f));
        pad.rt = uint8_t(std::lround(f.throttle * 255.0f));
        pad.lt = uint8_t(std::lround(f.brake * 255.0f));
        pad.buttons = uint16_t(f.buttons | shift_bits | (pad.buttons & kMenuMask));
    } else {
        pad.buttons = uint16_t(pad.buttons | (f.buttons & kMenuMask));
    }
    return true;
}

}  // namespace larecomp::wheel

#endif  // REXGLUE_HAS_XEO3_TARGET
