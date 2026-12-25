#pragma once
//
// The steering wheel setup as a state machine: which step it is on, what it says, what it has learned. No
// window, SDL or game code; the window (mc_engine/ui/wheel_setup.cpp) feeds it the devices and the player's
// Next / Skip / Back / Cancel, and wheel_setup_test.cpp does the same with made-up devices.
//
// No step runs against a clock. A step waits until something clear happened (a wheel held still at one side, a
// pedal pressed and let go, a button pressed) or until the player moves on.
//

#include "wheel_multi_core.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace larecomp::wheel::setup {

enum class Mode { kEverything, kCentre, kPedals, kButtons };

enum class Step {
    kAsk,       // a wheel with no profile was found: set it up now?
    kNoWheel,   // nothing is connected
    kStart,     // a profile exists: what to redo
    kCentre,    // hold the wheel straight
    kLeft,
    kRight,
    kRotation,  // the angle the wheel is set to
    kThrottle,
    kBrake,
    kButton,    // one of kButtonSteps
    kGear,      // one of kGearOrder
    kDone,      // ready to save
    kTest,      // the live result of the saved profile
    kClosed,    // saved or cancelled
};

struct ButtonStep {
    const char* action;  // the name in wheel_profiles.ini
    const char* text;
};
inline constexpr ButtonStep kButtonSteps[] = {
    {"RB", "Press the right paddle (shift up)."},
    {"LB", "Press the left paddle (shift down)."},
    {"A", "Press the button you want as A (OK)."},
    {"B", "Press the button you want as B (back)."},
    {"START", "Press the button you want as Start (pause)."},
    {"BACK", "Press the button you want as Back (map)."},
    {"X", "Press the button you want as X."},
    {"Y", "Press the button you want as Y (camera)."},
    // The rest of what the game can read from a wheel, for the spare buttons. Optional.
    {"L3", "Spare button? Press it to use it as L3, or choose Skip."},
    {"R3", "Spare button? Press it to use it as R3, or choose Skip."},
    // Only for a wheel with no D-pad of its own.
    {"UP", "Press the button you want as D-pad up, or choose Skip."},
    {"DOWN", "Press the button you want as D-pad down, or choose Skip."},
    {"LEFT", "Press the button you want as D-pad left, or choose Skip."},
    {"RIGHT", "Press the button you want as D-pad right, or choose Skip."},
};
inline constexpr int kButtonCount = int(sizeof(kButtonSteps) / sizeof(kButtonSteps[0]));
inline constexpr int kButtonsWithDpad = kButtonCount - 4;  // the pages a wheel with a D-pad gets
inline constexpr int kGearOrder[8] = {1, 2, 3, 4, 5, 6, 7, 0};  // 0 = reverse

inline constexpr int kHeld = 600;          // raw jitter that still counts as holding still
inline constexpr int64_t kHoldMs = 1000;   // a wheel held at one side
inline constexpr int64_t kRestMs = 700;    // a pedal let go
inline constexpr int kStartRows = 5;           // the start page's choices, in Mode's order, then the test
inline constexpr int kLockToLock = 20000;  // left and right have to be at least this far apart
inline constexpr const char* kShifterInGear = "Take the shifter out of gear first.";
// The game shifts by hand only in a Manual control style; these are the names its own menus use.
inline constexpr const char* kShifterNeedsManual =
    "The shifter needs Manual transmission. In the game's OPTIONS, CONTROLLER, CONTROL STYLE, choose RACING WHEEL - "
    "MANUAL.";

// Whether to say it: the lever has been seen to work, and the player's control style is known to be Automatic.
// transmission: 1 Manual, 0 Automatic, -1 not known yet.
inline bool TellManual(Step step, bool lever_moved, int transmission) {
    return lever_moved && transmission == 0 && (step == Step::kGear || step == Step::kDone || step == Step::kTest);
}

struct Device {
    const multi::Input* in = nullptr;
    multi::Id id;
    std::string name;
};

struct Pedal {
    multi::Id dev;
    int axis = -1;
    int rest = 0, full = 0;
    bool Set() const { return axis >= 0; }
};
struct Press {
    multi::Id dev;
    int button = -1;
    bool Set() const { return button >= 0; }
};

// What has been learned. Nothing is written until the end.
struct Draft {
    multi::Id wheel;
    int steer_axis = -1;
    bool invert_steer = false;
    int steer_center = 0;
    int rotation = 0;  // degrees; 0 keeps the default
    std::array<Pedal, 3> pedal;
    bool combined = false;
    std::array<Press, kButtonCount> button;
    std::array<Press, 8> gear;  // [0] reverse
};

// The lines the draft puts into the wheel's section.
inline std::string Lines(const Draft& d, Mode mode, const std::string& wheel_name) {
    std::string out;
    auto add = [&out](const std::string& k, const std::string& v) { out += k + " = " + v + "\n"; };
    multi::Others other;
    if (mode == Mode::kCentre) {
        add("steer_center", std::to_string(d.steer_center));
        return out;
    }
    if (mode == Mode::kEverything) {
        add("name", wheel_name);
        add("steer_axis", std::to_string(d.steer_axis));
        add("invert_steer", d.invert_steer ? "1" : "0");
        if (d.steer_center != 0) add("steer_center", std::to_string(d.steer_center));
        if (d.rotation > 0) add("device_range", std::to_string(d.rotation));
    }
    if (mode == Mode::kEverything || mode == Mode::kPedals) {
        static const char* names[3] = {"throttle", "brake", "clutch"};
        for (int i = 0; i < 3; ++i) {
            const Pedal& p = d.pedal[size_t(i)];
            if (!p.Set()) continue;
            if (p.dev == d.wheel) {
                add(std::string(names[i]) + "_axis", std::to_string(p.axis));
                add(std::string(names[i]) + "_rest", std::to_string(p.rest));
                add(std::string(names[i]) + "_full", std::to_string(p.full));
            } else {
                other.pedal[i] = {p.dev, p.axis, p.rest, p.full};
            }
        }
        if (d.combined) {
            add("combined_pedals", "1");
            // Driving reads "above rest" as the accelerator, so an axis that goes down with it is turned round.
            if (d.pedal[0].full < d.pedal[0].rest) add("invert_throttle", "1");
        }
    }
    if (mode == Mode::kEverything || mode == Mode::kButtons) {
        for (int i = 0; i < kButtonCount; ++i) {
            const Press& b = d.button[size_t(i)];
            if (!b.Set()) continue;
            if (b.dev == d.wheel) add("button." + std::to_string(b.button), kButtonSteps[i].action);
            else other.buttons.push_back({b.dev, b.button, kButtonSteps[i].action});
        }
        for (int g = 0; g < 8; ++g) {
            const Press& b = d.gear[size_t(g)];
            if (!b.Set()) continue;
            if (b.dev == d.wheel) add("gear." + (g == 0 ? std::string("r") : std::to_string(g)), std::to_string(b.button));
            else other.gear[size_t(g)] = {b.dev, b.button};
        }
    }
    return out + other.Lines();
}

// Whether an old line gives way to the draft. When only a part is set up again, what the player skipped stays: a
// line goes only if the draft has a new answer for the same pedal, action, button or gear.
inline bool Replaced(const Draft& d, Mode mode, const std::string& key, const std::string& value) {
    auto same = [](const std::string& a, const std::string& b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            if ((a[i] | 0x20) != (b[i] | 0x20)) return false;
        }
        return true;
    };
    auto starts = [&key](const char* p) { return key.rfind(p, 0) == 0; };
    if (mode == Mode::kEverything) return true;
    if (mode == Mode::kCentre) return key == "steer_center";
    if (mode == Mode::kPedals) {
        // One axis for both pedals is a new answer for the brake too.
        const bool gas = d.pedal[0].Set(), brake = d.pedal[1].Set() || d.combined;
        if (key == "combined_pedals") return gas || brake;
        if (key == "invert_throttle") return gas;
        if (key == "invert_brake") return brake;
        return (gas && starts("throttle_")) || (brake && starts("brake_"));
    }
    if (starts("button.") || starts("button_other.")) {
        for (int i = 0; i < kButtonCount; ++i) {
            const Press& b = d.button[size_t(i)];
            if (!b.Set()) continue;
            if (same(value, kButtonSteps[i].action)) return true;
            const std::string n = std::to_string(b.button);
            if (key == (b.dev == d.wheel ? "button." + n : "button_other." + multi::Format(b.dev) + "." + n)) return true;
        }
    }
    if (starts("gear.") || starts("gear_other.")) {
        for (int g = 0; g < 8; ++g) {
            const std::string name = g == 0 ? std::string("r") : std::to_string(g);
            if (d.gear[size_t(g)].Set() && (key == "gear." + name || key == "gear_other." + name)) return true;
        }
    }
    return false;
}

// The file's text with the draft in the wheel's section: the keys `mode` sets up again are replaced, the rest of
// the section and of the file stay.
inline std::string Apply(const std::string& text, const std::string& section, const Draft& d, Mode mode,
                         const std::string& wheel_name) {
    auto trim = [](const std::string& s) {
        const size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return std::string();
        return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
    };
    auto lower = [](std::string s) {
        for (char& c : s) {
            if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
        }
        return s;
    };
    const std::string header = "[" + lower(section) + "]";
    std::string before, kept, after;
    bool inside = false, found = false;
    for (size_t at = 0; at < text.size();) {
        size_t nl = text.find('\n', at);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(at, nl - at);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        at = nl + 1;
        const std::string t = trim(line);
        if (!t.empty() && t.front() == '[' && t.back() == ']') {
            inside = lower(t) == header;
            if (inside) {
                found = true;
                continue;
            }
        }
        if (inside) {
            if (mode == Mode::kEverything || t.empty()) continue;
            const size_t eq = t.find('=');
            const std::string key = eq == std::string::npos ? std::string() : lower(trim(t.substr(0, eq)));
            // "setup = declined" goes once anything has been set up.
            const std::string value = eq == std::string::npos ? std::string() : trim(t.substr(eq + 1));
            if (!Replaced(d, mode, key, value) && key != "setup") kept += line + "\n";
        } else {
            (found ? after : before) += line + "\n";
        }
    }
    if (!before.empty() && (before.size() < 2 || before.substr(before.size() - 2) != "\n\n")) before += "\n";
    std::string out = before + "[" + section + "]\n" + kept + Lines(d, mode, wheel_name);
    if (!after.empty()) out += "\n" + after;
    return out;
}

// What the player can do on this page.
struct Choices {
    bool next = false, skip = false, back = false, cancel = true;
};

class Machine {
public:
    // Opens the window. has_profile: the wheel has a section already, so ask what to redo. `wheel` and
    // `steer_axis` are what that profile drives with now (kept when only pedals or buttons are redone).
    void Open(bool has_profile, multi::Id wheel = {}, int steer_axis = -1, int rotation = 0) {
        *this = Machine();
        saved_rotation_ = rotation;
        has_profile_ = has_profile;
        wheel_ = wheel;
        steer_axis_ = steer_axis;
        step_ = has_profile ? Step::kStart : Step::kCentre;
        Fresh();
    }

    // Opens on the question a new wheel gets.
    void Ask() {
        Open(false);
        step_ = Step::kAsk;
    }

    // The window is on screen. Until then the question counts nothing from the wheel.
    void Drawn() { drawn_ = true; }

    // Debug: shows a page without going through the ones before it, for pictures. Do not Update() it.
    void Preview(Step step, bool spare = false) {
        Open(true);
        step_ = step;
        index_ = step == Step::kGear ? 0 : spare ? 8 : 2;  // 8: the first spare button's page
    }

    void Choose(Mode mode) {
        if (step_ != Step::kStart) return;
        mode_ = mode;
        draft_ = Draft();
        draft_.wheel = wheel_;
        draft_.steer_axis = steer_axis_;
        draft_.rotation = saved_rotation_;
        entry_ = draft_;
        Enter(mode == Mode::kEverything || mode == Mode::kCentre ? Step::kCentre
              : mode == Mode::kPedals                            ? Step::kThrottle
                                                                 : Step::kButton,
              0);
    }
    void Test() {
        if (step_ == Step::kStart) step_ = Step::kTest;
    }
    void SetRotation(int degrees) { draft_.rotation = degrees >= 90 && degrees <= 3600 ? degrees : 0; }

    // Once per frame with every joystick that is connected (each id once).
    void Update(const std::vector<Device>& devices, int64_t now_ms) {
        if (step_ == Step::kClosed) return;
        if (devices.empty()) {
            if (step_ != Step::kNoWheel) {
                resume_ = step_;
                step_ = Step::kNoWheel;
            }
            devices_.clear();
            return;
        }
        if (step_ == Step::kNoWheel) {
            step_ = resume_;
            Fresh();
        }
        bool changed = devices.size() != devices_.size();
        for (size_t i = 0; i < devices.size() && !changed; ++i) changed = !(devices[i].id == devices_[i].id);
        devices_ = devices;
        if (changed) Fresh();  // watching starts over; what was learned stays
        now_ = now_ms;
        if (WheelButtons(changed)) return;  // a button moved the setup on: the new page starts on the next frame
        if (fresh_) Baseline();
        Track();
        switch (step_) {
            case Step::kLeft: Left(); break;
            case Step::kRight: Right(); break;
            case Step::kThrottle: PedalStep(0); break;
            case Step::kBrake: PedalStep(1); break;
            case Step::kGear: GearStepUpdate(); break;
            default: break;
        }
    }

    void Next() {
        if (!Can().next) return;
        switch (step_) {
            case Step::kAsk: Enter(Step::kCentre, 0); break;
            case Step::kCentre: TakeCentre(); break;
            case Step::kRotation: Enter(Step::kThrottle, 0); break;
            case Step::kThrottle: TakePedal(0); break;
            case Step::kBrake: TakePedal(1); break;
            case Step::kDone:
                saved_ = true;
                step_ = Step::kClosed;
                break;
            case Step::kTest: step_ = Step::kStart; break;
            default: break;
        }
    }

    void Skip() {
        if (!Can().skip) return;
        switch (step_) {
            case Step::kAsk:  // "Don't ask again"; "Not now" is Cancel, and the next start asks
                declined_ = true;
                step_ = Step::kClosed;
                break;
            case Step::kRotation:
                draft_.rotation = saved_rotation_;
                Enter(Step::kThrottle, 0);
                break;
            case Step::kButton: NextButton(); break;
            case Step::kGear:
                if (index_ == 0) Enter(Step::kDone, 0);  // no H-shifter
                else if (index_ < 7) Enter(Step::kGear, 7);  // no more forward gears: reverse
                else Enter(Step::kDone, 0);
                break;
            default: break;
        }
    }

    void Back() {
        if (!Can().back) return;
        if (step_ == Step::kTest || history_.empty()) {
            if (has_profile_) step_ = Step::kStart;
            history_.clear();
            return;
        }
        const Snapshot s = history_.back();
        history_.pop_back();
        step_ = s.step;
        index_ = s.index;
        draft_ = entry_ = s.draft;
        note_.clear();
        Fresh();
    }

    // The file could not be written after Save: the window stays, with what was learned.
    void SaveFailed() {
        step_ = Step::kDone;
        saved_ = false;
        note_ = "Could not save. Check that wheel_profiles.ini is not read-only and that the disk is not full.";
    }

    void Cancel() {
        saved_ = false;
        step_ = Step::kClosed;
    }

    Choices Can() const {
        Choices c;
        const bool learning = step_ != Step::kAsk && step_ != Step::kStart && step_ != Step::kNoWheel && step_ != Step::kClosed;
        c.back = learning && (step_ == Step::kTest || has_profile_ || !history_.empty());
        switch (step_) {
            case Step::kAsk: c.next = c.skip = true; break;
            case Step::kCentre:
            case Step::kDone:
            case Step::kTest: c.next = true; break;
            case Step::kRotation: c.next = c.skip = true; break;
            case Step::kThrottle:
            case Step::kBrake: c.next = moved_.axis >= 0; break;
            case Step::kButton:
            case Step::kGear: c.skip = true; break;
            default: break;
        }
        return c;
    }

    Step step() const { return step_; }
    Mode mode() const { return mode_; }
    bool closed() const { return step_ == Step::kClosed; }
    bool saved() const { return saved_; }
    bool declined() const { return declined_; }
    const Draft& draft() const { return draft_; }
    const std::vector<Device>& devices() const { return devices_; }

    // The one sentence of the page.
    std::string Text() const {
        switch (step_) {
            case Step::kAsk:
                return "A steering wheel was found. Set it up now? It takes about two minutes, and you can do it later in "
                       "the CONTROLLER menu.";
            case Step::kNoWheel:
                return "No wheel found. Plug it in, with its pedals, and check that your computer sees it.";
            case Step::kStart: return "What do you want to set up?";
            case Step::kCentre: return "Hold the wheel straight, let go of the pedals, then choose Next.";
            case Step::kLeft: return "Turn the wheel all the way left and hold it there.";
            case Step::kRight: return "Now turn the wheel all the way right and hold it there.";
            case Step::kRotation: return "How far is your wheel set to turn in its own software?";
            case Step::kThrottle: return "Press the accelerator all the way down, then let go.";
            case Step::kBrake: return "Press the brake all the way down, then let go.";
            case Step::kButton: return kButtonSteps[index_].text;
            case Step::kGear:
                if (index_ == 0) return "Have an H-shifter? Put it in 1st gear. No shifter? Choose Skip.";
                if (index_ == 7) return "Put the shifter in reverse.";
                return "Put the shifter in gear " + std::to_string(kGearOrder[index_]) + ". No more gears? Choose Skip.";
            case Step::kDone: return "All done. Choose Save to keep these settings.";
            case Step::kTest: return "Turn the wheel, press the pedals and buttons, and check what the game reads.";
            case Step::kClosed: break;
        }
        return {};
    }

    // The start page's row that a wheel button chooses.
    int Cursor() const { return cursor_; }

    // How to do this page with nothing but the wheel, or empty.
    std::string Hint() const {
        const std::string left = Can().back ? "D-pad left is Back." : "D-pad left is Cancel.";
        switch (step_) {
            case Step::kAsk: return "Wheel: D-pad up to set it up, D-pad down for Not now.";
            case Step::kStart: return "Wheel: D-pad up and down to choose, a button to start, D-pad left to close.";
            case Step::kCentre:
            case Step::kThrottle:
            case Step::kBrake: return "Wheel: a button is Next, " + left;
            case Step::kRotation: return "Wheel: D-pad up and down to choose, a button is Next, " + left;
            case Step::kButton:
            case Step::kGear: return "Wheel: D-pad down is Skip, " + left;
            case Step::kLeft:
            case Step::kRight: return "Wheel: " + left;
            case Step::kDone: return "Wheel: a button saves, " + left;
            case Step::kNoWheel:
            case Step::kTest:  // being tried out
            case Step::kClosed: break;
        }
        return {};
    }

    // A second line about what just happened, or empty.
    const std::string& Note() const { return note_; }

private:
    struct Snapshot {
        Step step;
        int index;
        Draft draft;
    };
    struct ButtonAt {
        multi::Id dev;
        int button = -1;
    };
    struct AxisTrack {
        multi::Travel travel;
        bool heard = false;
        int first = 0;  // the first thing the axis sent
        int held_value = 0;
        int64_t held_since = 0;
    };
    struct Found {
        multi::Id dev;
        int axis = -1;
    };

    void Fresh() {
        fresh_ = true;
        moved_ = {};
    }

    void Enter(Step step, int index) {
        history_.push_back({step_, index_, entry_});  // as it was when the step being left began
        entry_ = draft_;
        step_ = step;
        index_ = index;
        note_.clear();
        Fresh();
    }

    void Baseline() {
        fresh_ = false;
        track_.assign(devices_.size(), {});
        silent_.assign(devices_.size(), true);
        was_.assign(devices_.size(), {});
        for (size_t d = 0; d < devices_.size(); ++d) {
            const multi::Input& in = *devices_[d].in;
            for (int a = 0; a < in.Axes() && a < multi::kAxes; ++a) {
                AxisTrack& t = track_[d][size_t(a)];
                t.travel.base = t.travel.extreme = t.held_value = in.Axis(a);
                t.held_since = now_;
                if (std::abs(t.travel.base) > multi::kUnread) {
                    t.heard = true;
                    t.first = t.travel.base;
                    silent_[d] = false;
                    t.travel.lo = t.travel.hi = t.travel.base;
                }
            }
            for (int i = 0; i < in.Buttons() && i < multi::kButtons; ++i) was_[d][size_t(i)] = in.Button(i);
        }
        // A lever that is in gear already says nothing until it is moved, so the first gear page says what to do.
        if (step_ == Step::kGear && index_ == 0 && LeverDown()) note_ = kShifterInGear;
    }

    // A button that could be a shifter's is down: any that has not been given to something else.
    bool LeverDown() const {
        for (const Device& d : devices_) {
            for (int i = 0; i < d.in->Buttons() && i < multi::kButtons; ++i) {
                if (d.in->Button(i) && !Taken(d.id, i)) return true;
            }
        }
        return false;
    }

    void Track() {
        for (size_t d = 0; d < devices_.size(); ++d) {
            const multi::Input& in = *devices_[d].in;
            std::array<multi::Travel, multi::kAxes> travel;
            for (int a = 0; a < in.Axes() && a < multi::kAxes; ++a) {
                AxisTrack& t = track_[d][size_t(a)];
                const int v = in.Axis(a);
                if (std::abs(v) > multi::kUnread) {
                    if (!t.heard) {
                        t.heard = true;
                        t.first = v;
                    }
                    t.travel.lo = std::min(t.travel.lo, v);
                    t.travel.hi = std::max(t.travel.hi, v);
                }
                if (std::abs(v - t.travel.base) > std::abs(t.travel.extreme - t.travel.base)) t.travel.extreme = v;
                if (std::abs(v - t.held_value) > kHeld) {
                    t.held_value = v;
                    t.held_since = now_;
                }
                travel[size_t(a)] = t.travel;
            }
            multi::SetDeltas(travel, in.Axes(), silent_[d]);
            for (int a = 0; a < in.Axes() && a < multi::kAxes; ++a) {
                track_[d][size_t(a)].travel.delta = travel[size_t(a)].delta;
            }
        }
    }

    int IndexOf(multi::Id id) const {
        for (size_t d = 0; d < devices_.size(); ++d) {
            if (devices_[d].id == id) return int(d);
        }
        return -1;
    }

    // The axis that clearly moved most. taken: axes that are something else already.
    multi::Found Moved(const std::vector<Found>& taken, Found& out) const {
        multi::Travels t(track_.size());
        for (size_t d = 0; d < track_.size(); ++d) {
            for (int a = 0; a < multi::kAxes; ++a) t[d][size_t(a)] = track_[d][size_t(a)].travel;
        }
        std::vector<multi::Control> skip;
        for (const Found& f : taken) {
            const int d = IndexOf(f.dev);
            if (d >= 0) skip.push_back({d, f.axis});
        }
        multi::Control c;
        const multi::Found found = multi::Best(t, skip, multi::kMoved, c);
        out = found == multi::Found::kOne ? Found{devices_[size_t(c.device)].id, c.index} : Found{};
        return found;
    }

    void TakeCentre() {
        centre_.clear();
        for (const Device& d : devices_) {
            std::array<int, multi::kAxes> v{};
            for (int a = 0; a < d.in->Axes() && a < multi::kAxes; ++a) v[size_t(a)] = d.in->Axis(a);
            centre_.push_back({d.id, v});
        }
        if (mode_ == Mode::kCentre) {
            const int d = IndexOf(draft_.wheel);
            if (d < 0 || draft_.steer_axis < 0 || draft_.steer_axis >= devices_[size_t(d)].in->Axes()) {
                note_ = "The wheel of the saved settings is not connected.";
                return;
            }
            const int v = devices_[size_t(d)].in->Axis(draft_.steer_axis);
            if (std::abs(v) > 16000) {
                note_ = "The wheel is turned far to one side. Hold it straight and choose Next again.";
                return;
            }
            draft_.steer_center = v;
            Enter(Step::kDone, 0);
            return;
        }
        Enter(Step::kLeft, 0);
    }

    int CentreOf(multi::Id id, int axis) const {
        for (const auto& c : centre_) {
            if (c.first == id) return c.second[size_t(axis)];
        }
        return 0;
    }

    void Left() {
        Found f;
        const multi::Found found = Moved({}, f);
        if (found == multi::Found::kTwoAlike) note_ = "More than one thing moved. Move only the wheel.";
        if (found != multi::Found::kOne) return;
        const int d = IndexOf(f.dev);
        const AxisTrack& t = track_[size_t(d)][size_t(f.axis)];
        const int v = devices_[size_t(d)].in->Axis(f.axis);
        const int centre = CentreOf(f.dev, f.axis);
        if (std::abs(v - centre) < multi::kMoved || now_ - t.held_since < kHoldMs) return;
        draft_.wheel = f.dev;
        draft_.steer_axis = f.axis;
        left_ = v;
        draft_.steer_center = std::abs(centre) > 300 ? centre : 0;
        Enter(Step::kRight, 0);
    }

    void Right() {
        const int d = IndexOf(draft_.wheel);
        if (d < 0) return;
        const int v = devices_[size_t(d)].in->Axis(draft_.steer_axis);
        const int centre = CentreOf(draft_.wheel, draft_.steer_axis);
        const bool other_side = (left_ > centre) ? v < centre : v > centre;
        if (!other_side || std::abs(v - left_) < kLockToLock ||
            now_ - track_[size_t(d)][size_t(draft_.steer_axis)].held_since < kHoldMs) {
            return;
        }
        draft_.invert_steer = left_ > v;
        Enter(Step::kRotation, 0);
    }

    std::vector<Found> TakenAxes(int slot) const {
        std::vector<Found> taken;
        if (draft_.steer_axis >= 0) taken.push_back({draft_.wheel, draft_.steer_axis});
        // The brake may be the accelerator's axis going the other way, so that one is looked at separately.
        for (int i = 0; i < slot; ++i) {
            if (draft_.pedal[size_t(i)].Set()) taken.push_back({draft_.pedal[size_t(i)].dev, draft_.pedal[size_t(i)].axis});
        }
        return taken;
    }

    // The accelerator's axis now moved the other way from the middle: one axis for both pedals.
    bool CombinedBrake() const {
        const Pedal& gas = draft_.pedal[0];
        const int d = gas.Set() ? IndexOf(gas.dev) : -1;
        if (d < 0 || std::abs(gas.rest) >= multi::kMoved) return false;
        const multi::Travel& t = track_[size_t(d)][size_t(gas.axis)].travel;
        const int far = gas.full > gas.rest ? t.lo : t.hi;
        if (t.hi < t.lo || std::abs(far - gas.rest) < multi::kMoved) return false;
        return (gas.full > gas.rest) ? far < gas.rest : far > gas.rest;
    }

    void PedalStep(int slot) {
        Found f;
        multi::Found found = Moved(TakenAxes(slot), f);
        combined_now_ = false;
        if (slot == 1 && found == multi::Found::kNothing && CombinedBrake()) {
            found = multi::Found::kOne;
            f = {draft_.pedal[0].dev, draft_.pedal[0].axis};
            combined_now_ = true;
        }
        if (found == multi::Found::kTwoAlike) {
            note_ = "Two things moved at once. Let go of everything and press only this pedal.";
            moved_ = {};
            if (Quiet()) Fresh();
            return;
        }
        if (found != multi::Found::kOne) return;
        moved_ = f;
        note_ = "Now let go. If it is already released, choose Next.";
        const int d = IndexOf(f.dev);
        const AxisTrack& t = track_[size_t(d)][size_t(f.axis)];
        const int v = devices_[size_t(d)].in->Axis(f.axis);
        const int start = combined_now_ ? draft_.pedal[0].rest : t.travel.base;
        const bool known = combined_now_ || !multi::RestUnknown(t.travel);
        // A device that had sent nothing has no starting point: the first thing this axis sent stands in for it.
        const int from = known ? start : t.first;
        const int far = std::abs(t.travel.hi - from) > std::abs(t.travel.lo - from) ? t.travel.hi : t.travel.lo;
        // Back near where it started, or past it.
        const bool back = std::abs(v - from) * 4 < std::abs(far - from) || int64_t(v - from) * (far - from) <= 0;
        if (now_ - t.held_since >= kRestMs && back) TakePedal(slot);
    }

    // Every axis has held still for a moment.
    bool Quiet() const {
        for (const auto& dev : track_) {
            for (const AxisTrack& t : dev) {
                if (now_ - t.held_since < kRestMs) return false;
            }
        }
        return true;
    }

    void TakePedal(int slot) {
        const int d = moved_.axis >= 0 ? IndexOf(moved_.dev) : -1;
        if (d < 0) return;
        const multi::Travel& t = track_[size_t(d)][size_t(moved_.axis)].travel;
        const int v = devices_[size_t(d)].in->Axis(moved_.axis);
        if (combined_now_) {
            draft_.combined = true;
        } else {
            Pedal p{moved_.dev, moved_.axis, v, 0};
            if (t.hi >= t.lo) p.full = std::abs(t.hi - v) >= std::abs(t.lo - v) ? t.hi : t.lo;
            // A pedal that had a starting point has to be back near it.
            const bool still_down = !multi::RestUnknown(t) && std::abs(v - t.base) * 4 >= std::abs(p.full - t.base);
            if (still_down || std::abs(p.full - p.rest) < multi::kMoved) {
                note_ = "Let go of the pedal, then choose Next.";
                return;
            }
            draft_.pedal[size_t(slot)] = p;
        }
        if (slot == 0) Enter(Step::kBrake, 0);
        else AfterPedals();  // no clutch: the game has none
    }

    void AfterPedals() {
        if (mode_ == Mode::kPedals) Enter(Step::kDone, 0);
        else Enter(Step::kButton, 0);
    }

    // The button pages this wheel gets: a D-pad of its own already is up, down, left and right.
    int ButtonPages() const {
        const int d = IndexOf(draft_.wheel);
        return d >= 0 && devices_[size_t(d)].in->Hats() > 0 ? kButtonsWithDpad : kButtonCount;
    }

    void NextButton() {
        if (index_ + 1 < ButtonPages()) Enter(Step::kButton, index_ + 1);
        else Enter(Step::kGear, 0);
    }

    bool Taken(multi::Id id, int button) const {
        for (const Press& p : draft_.button) {
            if (p.Set() && p.dev == id && p.button == button) return true;
        }
        for (const Press& p : draft_.gear) {
            if (p.Set() && p.dev == id && p.button == button) return true;
        }
        return false;
    }

    // Shifters stay in gear, so a gear is taken as it goes in.
    void GearStepUpdate() {
        if (note_ == kShifterInGear && !LeverDown()) note_.clear();
        for (size_t d = 0; d < devices_.size(); ++d) {
            const multi::Input& in = *devices_[d].in;
            for (int i = 0; i < in.Buttons() && i < multi::kButtons; ++i) {
                const bool down = in.Button(i);
                const bool was = was_[d][size_t(i)];
                was_[d][size_t(i)] = down;
                if (!down || was) continue;
                if (Taken(devices_[d].id, i)) {
                    note_ = "That button is already used. Press another one, or choose Skip.";
                    continue;
                }
                draft_.gear[size_t(kGearOrder[index_])] = {devices_[d].id, i};
                if (index_ < 7) Enter(Step::kGear, index_ + 1);
                else Enter(Step::kDone, 0);
                return;
            }
        }
    }

    // The wheel's own buttons and D-pad work the window, for a player with no mouse, keyboard or gamepad: a button
    // is Next (on the pages that ask for one, it is the answer), D-pad left is Back and D-pad down is Skip. A button
    // acts when it comes up, so it does not reach the game when the window closes. Only presses that began on this
    // page count, and none on the test page, where the player is trying the wheel out. True when the page changed.
    bool WheelButtons(bool devices_changed) {
        const Step step = step_;
        const int index = index_;
        // The question is taken as new until the window is on screen: what is down then is not an answer to it.
        if (devices_changed || step != nav_step_ || index != nav_index_ || (step == Step::kAsk && !drawn_)) {
            nav_step_ = step;
            nav_index_ = index;
            pressed_ = {};
            nav_was_.assign(devices_.size(), {});
            hat_was_.assign(devices_.size(), 0);
            for (size_t d = 0; d < devices_.size(); ++d) {
                const multi::Input& in = *devices_[d].in;
                for (int i = 0; i < in.Buttons() && i < multi::kButtons; ++i) nav_was_[d][size_t(i)] = in.Button(i);
                if (in.Hats() > 0) hat_was_[d] = in.Hat(0);
            }
            return false;
        }
        if (step == Step::kTest) return false;
        int hat = 0;
        for (size_t d = 0; d < devices_.size(); ++d) {
            const multi::Input& in = *devices_[d].in;
            const int h = in.Hats() > 0 ? in.Hat(0) : 0;
            hat |= h & ~hat_was_[d];
            hat_was_[d] = h;
            for (int i = 0; i < in.Buttons() && i < multi::kButtons; ++i) {
                const bool down = in.Button(i);
                if (down && !nav_was_[d][size_t(i)]) pressed_ = {devices_[d].id, i};
                nav_was_[d][size_t(i)] = down;
            }
        }
        if (hat) Hat(hat);
        if (step_ == step && index_ == index && pressed_.button >= 0) {
            const int d = IndexOf(pressed_.dev);
            if (d >= 0 && !devices_[size_t(d)].in->Button(pressed_.button)) {
                const ButtonAt press = pressed_;
                pressed_ = {};
                Release(press);
            }
        }
        return step_ != step || index_ != index;
    }

    void Hat(int pressed) {
        constexpr int kUp = 1, kDown = 4, kLeftward = 8;  // as SDL numbers a hat
        if (step_ == Step::kAsk) {  // answered by up or down and nothing else
            if (pressed & kUp) Next();
            else if (pressed & kDown) Cancel();
            return;
        }
        if (pressed & kLeftward) {
            if (Can().back) Back();
            else Cancel();
            return;
        }
        const int by = (pressed & kDown) ? 1 : (pressed & kUp) ? -1 : 0;
        if (by == 0) return;
        if (step_ == Step::kStart) {
            cursor_ = (cursor_ + by + kStartRows) % kStartRows;
        } else if (step_ == Step::kRotation) {
            constexpr int presets[] = {270, 360, 540, 900, 1080};
            const int now = draft_.rotation > 0 ? draft_.rotation : 900;
            int at = 0;
            while (at < 4 && presets[at] < now) ++at;
            draft_.rotation = presets[at + by < 0 ? 0 : at + by > 4 ? 4 : at + by];
        } else if (by > 0) {
            Skip();  // nothing on the pages without one
        }
    }

    // A wheel button pressed on this page has come up.
    void Release(const ButtonAt& press) {
        switch (step_) {
            case Step::kButton:
                if (Taken(press.dev, press.button)) {
                    note_ = "That button is already used. Press another one, or choose Skip.";
                    return;
                }
                draft_.button[size_t(index_)] = {press.dev, press.button};
                NextButton();
                return;
            case Step::kAsk:   // the D-pad's question
            case Step::kGear:  // taken as it goes in (GearStepUpdate)
                return;
            case Step::kStart:
                if (cursor_ == kStartRows - 1) Test();
                else Choose(Mode(cursor_));
                return;
            default: Next(); return;
        }
    }

    Step step_ = Step::kClosed, resume_ = Step::kCentre;
    Mode mode_ = Mode::kEverything;
    int index_ = 0;  // within kButton and kGear
    bool has_profile_ = false, saved_ = false, declined_ = false, fresh_ = true, combined_now_ = false;
    multi::Id wheel_;
    int steer_axis_ = -1;
    int left_ = 0;
    int64_t now_ = 0;
    Draft draft_, entry_;
    std::string note_;
    std::vector<Device> devices_;
    std::vector<std::array<AxisTrack, multi::kAxes>> track_;
    std::vector<bool> silent_;
    std::vector<std::array<bool, multi::kButtons>> was_;
    std::vector<std::pair<multi::Id, std::array<int, multi::kAxes>>> centre_;
    std::vector<Snapshot> history_;
    Found moved_;
    ButtonAt pressed_;  // the latest wheel button that went down on this page
    Step nav_step_ = Step::kClosed;
    int nav_index_ = 0, cursor_ = 0, saved_rotation_ = 0;
    bool drawn_ = false;
    std::vector<std::array<bool, multi::kButtons>> nav_was_;
    std::vector<int> hat_was_;
};

}  // namespace larecomp::wheel::setup
