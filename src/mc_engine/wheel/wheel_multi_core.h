#pragma once
//
// Pedals, buttons and a shifter that are USB devices of their own, next to the wheel.
//
// A wheel profile belongs to the device that steers. A control that lives on another device is named with its
// own keys, which carry everything about it (older games skip keys they do not know, so nothing in them is
// applied to the wrong axis):
//
//   throttle_other = 30b7:1001 axis 1 rest -32768 full 32767      (brake_other, clutch_other)
//   button_other.30b7:1001.3 = A
//   gear_other.1 = 30b7:1001 4                                    (gear_other.r for reverse)
//
// Also here: the rules the setup uses to tell which device and axis moved. No SDL, DirectInput or game code;
// wheel_multi_test.cpp drives all of it with made-up devices.
//

#include <algorithm>
#include <array>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace larecomp::wheel::multi {

inline constexpr int kAxes = 16;
inline constexpr int kButtons = 32;
inline constexpr int kMoved = 12000;  // the raw change that is a pedal going down
inline constexpr int kUnread = 256;  // an axis this close to 0 may not have sent anything yet

struct Id {
    uint16_t vid = 0, pid = 0;
    bool Empty() const { return vid == 0 && pid == 0; }
    bool operator==(const Id& o) const { return vid == o.vid && pid == o.pid; }
};

inline std::string Format(Id id) {
    char b[16];
    std::snprintf(b, sizeof b, "%04x:%04x", unsigned(id.vid), unsigned(id.pid));
    return b;
}

inline bool ParseId(const std::string& s, Id& out) {
    unsigned v = 0, p = 0;
    char extra = 0;
    if (s.size() != 9 || s[4] != ':' || std::sscanf(s.c_str(), "%4x:%4x%c", &v, &p, &extra) != 2) return false;
    out = {uint16_t(v), uint16_t(p)};
    return !out.Empty();
}

struct OtherAxis {
    Id dev;  // empty: the pedal is on the wheel itself, or there is none
    int axis = -1;
    int rest = INT_MIN, full = INT_MIN;  // INT_MIN: measured
    bool Set() const { return !dev.Empty() && axis >= 0 && axis < kAxes; }
};
struct OtherButton {
    Id dev;
    int button = 0;
    std::string action;  // the profile's button name: A, B, LB, ...
};
struct OtherGear {
    Id dev;
    int button = -1;
    bool Set() const { return !dev.Empty() && button >= 0 && button < kButtons; }
};

inline constexpr const char* kPedalKeys[3] = {"throttle_other", "brake_other", "clutch_other"};

struct Others {
    OtherAxis pedal[3];
    std::vector<OtherButton> buttons;
    std::array<OtherGear, 8> gear{};  // [0] reverse

    // True when the key is one of this file's; key in lower case.
    bool ApplyKey(const std::string& key, const std::string& val) {
        for (int i = 0; i < 3; ++i) {
            if (key != kPedalKeys[i]) continue;
            char id[16] = {};
            int axis = -1, used = 0;
            OtherAxis a;
            if (std::sscanf(val.c_str(), "%15s axis %d%n", id, &axis, &used) == 2 && ParseId(id, a.dev)) {
                a.axis = axis;
                const char* more = val.c_str() + used;
                int v = 0, n = 0;
                if (std::sscanf(more, " rest %d%n", &v, &n) == 1) {
                    a.rest = v;
                    more += n;
                }
                if (std::sscanf(more, " full %d", &v) == 1) a.full = v;
                pedal[i] = a;
            }
            return true;
        }
        if (key.rfind("button_other.", 0) == 0) {
            // button_other.vvvv:pppp.N
            OtherButton b;
            if (key.size() > 23 && key[22] == '.' && ParseId(key.substr(13, 9), b.dev)) {
                b.button = std::atoi(key.c_str() + 23);
                b.action = val;
                if (b.button >= 0 && b.button < kButtons) {
                    for (OtherButton& o : buttons) {
                        if (o.dev == b.dev && o.button == b.button) {
                            o = b;
                            return true;
                        }
                    }
                    buttons.push_back(b);
                }
            }
            return true;
        }
        if (key.rfind("gear_other.", 0) == 0) {
            const std::string g = key.substr(11);
            const int idx = g == "r" ? 0 : std::atoi(g.c_str());
            char id[16] = {};
            OtherGear o;
            if (idx >= 0 && idx < 8 && std::sscanf(val.c_str(), "%15s %d", id, &o.button) == 2 && ParseId(id, o.dev)) {
                gear[size_t(idx)] = o;
            }
            return true;
        }
        return false;
    }

    // The lines the setup writes.
    std::string Lines() const {
        std::string out;
        for (int i = 0; i < 3; ++i) {
            const OtherAxis& a = pedal[i];
            if (!a.Set()) continue;
            out += std::string(kPedalKeys[i]) + " = " + Format(a.dev) + " axis " + std::to_string(a.axis);
            if (a.rest != INT_MIN) out += " rest " + std::to_string(a.rest);
            if (a.full != INT_MIN) out += " full " + std::to_string(a.full);
            out += "\n";
        }
        for (const OtherButton& b : buttons) {
            out += "button_other." + Format(b.dev) + "." + std::to_string(b.button) + " = " + b.action + "\n";
        }
        for (int g = 0; g < 8; ++g) {
            if (!gear[size_t(g)].Set()) continue;
            out += "gear_other." + (g == 0 ? std::string("r") : std::to_string(g)) + " = " +
                   Format(gear[size_t(g)].dev) + " " + std::to_string(gear[size_t(g)].button) + "\n";
        }
        return out;
    }

    // Every other device the profile names, once each.
    std::vector<Id> Devices() const {
        std::vector<Id> out;
        auto add = [&out](Id id) {
            if (!id.Empty() && std::find(out.begin(), out.end(), id) == out.end()) out.push_back(id);
        };
        for (const OtherAxis& a : pedal) {
            if (a.Set()) add(a.dev);
        }
        for (const OtherButton& b : buttons) add(b.dev);
        for (const OtherGear& g : gear) {
            if (g.Set()) add(g.dev);
        }
        return out;
    }
};

// A pedal from 0 (released) to 1 (pressed). Rest is the profile's (INT_MIN: the measured one), full is the
// profile's or the far end of the axis. With auto-range and no profile value for full, full comes in to the
// farthest travel seen, once that is more than 40% of the way. `seen` starts at INT_MIN.
inline float PedalValue(int v, int profile_rest, int measured_rest, int profile_full, bool invert, bool autorange,
                        int& seen) {
    int r = profile_rest != INT_MIN ? profile_rest : measured_rest;
    const bool explicit_full = profile_full != INT_MIN;
    int f;
    if (explicit_full) f = profile_full;
    else if (r >= 16384) f = -32768;
    else if (r <= -16384) f = 32767;
    else f = v >= r ? 32767 : -32768;
    if (invert) {
        v = -v - 1;
        r = -r - 1;
        f = -f - 1;
    }
    float span = float(f - r);
    if (span == 0.0f) return 0.0f;
    if (!explicit_full && autorange && (r >= 16384 || r <= -16384)) {
        if (seen == INT_MIN) seen = r;
        seen = span > 0 ? std::max(seen, v) : std::min(seen, v);
        const float eff = float(seen - r);
        if (std::abs(eff) >= 0.4f * std::abs(span) && std::abs(eff) < std::abs(span)) span = eff;
    }
    return std::clamp(float(v - r) / span, 0.0f, 1.0f);
}

// A device as it is read, whichever way (SDL or DirectInput).
class Input {
public:
    virtual ~Input() = default;
    virtual int Axes() const = 0;
    virtual int Buttons() const = 0;
    virtual int Hats() const = 0;
    virtual int Axis(int i) const = 0;
    virtual bool Button(int i) const = 0;
    virtual int Hat(int i) const = 0;
};

// What is remembered about one other device while it is open. A new one for every opening.
struct ReadState {
    std::array<bool, kAxes> heard{};  // the axis has sent something other than "nothing yet"
    std::array<int, kAxes> rest{};    // the first thing it sent: the measured rest
    std::array<int, kAxes> seen;      // auto-range
    ReadState() { seen.fill(INT_MIN); }
    void Feed(const Input& in) {
        for (int a = 0; a < in.Axes() && a < kAxes; ++a) {
            const int v = in.Axis(a);
            if (!heard[size_t(a)] && std::abs(v) > kUnread) {
                heard[size_t(a)] = true;
                rest[size_t(a)] = v;
            }
        }
    }
    // The raw value, or 0 while the axis has sent nothing.
    int Raw(const Input& in, int a) const {
        return a >= 0 && a < in.Axes() && a < kAxes && heard[size_t(a)] ? in.Axis(a) : 0;
    }
};

// An axis that has sent nothing reads 0, which is half way down for a pedal that rests at an end. It counts as
// released until it has sent something, unless the profile says the pedal rests in the middle.
inline bool Readable(const ReadState& s, const Input& in, const OtherAxis& a) {
    if (a.axis < 0 || a.axis >= in.Axes() || a.axis >= kAxes) return false;
    return s.heard[size_t(a.axis)] || (a.rest != INT_MIN && std::abs(a.rest) <= kUnread);
}

inline float OtherPedal(ReadState& s, const Input* in, const OtherAxis& a, bool invert, bool autorange) {
    if (!in || !Readable(s, *in, a)) return 0.0f;
    return PedalValue(in->Axis(a.axis), a.rest, s.rest[size_t(a.axis)], a.full, invert, autorange,
                      s.seen[size_t(a.axis)]);
}

// Throttle one way from the middle, brake the other, on one axis of another device.
inline void OtherCombined(const ReadState& s, const Input* in, const OtherAxis& a, bool invert, float& throttle,
                          float& brake) {
    throttle = brake = 0.0f;
    if (!in || !Readable(s, *in, a)) return;
    const int v = in->Axis(a.axis);
    const int r = a.rest != INT_MIN ? a.rest : s.rest[size_t(a.axis)];
    throttle = v > r ? std::clamp(float(v - r) / float(32767 - r), 0.0f, 1.0f) : 0.0f;
    brake = v < r ? std::clamp(float(r - v) / float(r + 32768), 0.0f, 1.0f) : 0.0f;
    if (invert) std::swap(throttle, brake);
}

// ---------------------------------------------------------------------------
// Setup: which device and control moved
// ---------------------------------------------------------------------------

struct Control {
    int device = -1;  // index into the list watched
    int index = -1;   // axis or button on it
    bool operator==(const Control& o) const { return device == o.device && index == o.index; }
};

struct Env {
    virtual ~Env() = default;
    virtual void Update() = 0;  // lets the devices be read again
    virtual void Sleep(int ms) = 0;
    virtual int64_t NowMs() = 0;
};

struct Travel {
    int base = 0;              // where the axis was when watching began
    int extreme = 0;           // the farthest it got from there
    int delta = 0;             // how far that is
    int lo = INT_MAX, hi = INT_MIN;  // lowest and highest it sent, "nothing yet" left out
};
using Travels = std::vector<std::array<Travel, kAxes>>;

// How far each axis of one device counts as moved. For a device that had sent nothing ("silent") it is the range
// sent since. When no axis has a range but exactly one is far from 0, that one jumped there in one step.
inline void SetDeltas(std::array<Travel, kAxes>& travel, int axes, bool silent) {
    int ranged = 0, jumped = 0;
    for (int a = 0; a < axes && a < kAxes; ++a) {
        Travel& t = travel[size_t(a)];
        const int from_base = std::abs(t.extreme - t.base);
        t.delta = !silent ? from_base : t.hi >= t.lo ? t.hi - t.lo : 0;
        if (t.delta >= kMoved) ++ranged;
        if (from_base >= kMoved) ++jumped;
    }
    if (!silent || ranged > 0 || jumped != 1) return;
    for (int a = 0; a < axes && a < kAxes; ++a) travel[size_t(a)].delta = std::abs(travel[size_t(a)].extreme - travel[size_t(a)].base);
}

// Watches every axis of every device for ms. A device that had sent nothing when watching began (every axis
// still 0) is judged by the range of what it sends afterwards: its first report moves every pedal away from 0
// at once, pressed or not.
inline Travels Watch(const std::vector<const Input*>& devs, int ms, Env& env) {
    Travels out(devs.size());
    std::vector<bool> silent(devs.size(), true);
    env.Update();
    for (size_t d = 0; d < devs.size(); ++d) {
        for (int a = 0; a < devs[d]->Axes() && a < kAxes; ++a) {
            Travel& t = out[d][size_t(a)];
            t.base = t.extreme = devs[d]->Axis(a);
            if (std::abs(t.base) > kUnread) {
                silent[d] = false;
                t.lo = t.hi = t.base;
            }
        }
    }
    const int64_t t0 = env.NowMs();
    while (env.NowMs() - t0 < ms) {
        env.Update();
        for (size_t d = 0; d < devs.size(); ++d) {
            for (int a = 0; a < devs[d]->Axes() && a < kAxes; ++a) {
                Travel& t = out[d][size_t(a)];
                const int v = devs[d]->Axis(a);
                if (std::abs(v) > kUnread) {
                    t.lo = std::min(t.lo, v);
                    t.hi = std::max(t.hi, v);
                }
                if (std::abs(v - t.base) > std::abs(t.extreme - t.base)) t.extreme = v;
            }
        }
        env.Sleep(5);
    }
    for (size_t d = 0; d < devs.size(); ++d) SetDeltas(out[d], devs[d]->Axes(), silent[d]);
    return out;
}

enum class Found { kOne, kNothing, kTwoAlike };

// The axis of any device that moved most, if it clearly beat the others (those in `taken` left out).
inline Found Best(const Travels& t, const std::vector<Control>& taken, int min_delta, Control& out) {
    int best = 0, second = 0;
    out = {};
    for (size_t d = 0; d < t.size(); ++d) {
        for (int a = 0; a < kAxes; ++a) {
            const Control c{int(d), a};
            if (std::find(taken.begin(), taken.end(), c) != taken.end()) continue;
            const int dl = t[d][size_t(a)].delta;
            if (dl > best) {
                second = best;
                best = dl;
                out = c;
            } else {
                second = std::max(second, dl);
            }
        }
    }
    if (best < min_delta) return Found::kNothing;
    if (second * 10 > best * 7) return Found::kTwoAlike;
    return Found::kOne;
}

// Whether a pedal's rest has to be read again after it is let go: the axis read "nothing yet" when watching
// began, so that reading is not where it rests.
inline bool RestUnknown(const Travel& t) { return std::abs(t.base) <= kUnread; }

// The pedal's rest and full travel. released = what the axis reads once let go, only used when RestUnknown.
inline void RestAndFull(const Travel& t, int released, int& rest, int& full) {
    if (!RestUnknown(t) || t.hi < t.lo) {
        rest = t.base;
        full = t.extreme;
        return;
    }
    rest = released;
    full = std::abs(t.hi - rest) >= std::abs(t.lo - rest) ? t.hi : t.lo;
}

// Waits up to ms for a button of any device that was up to go down, then for it to come up again.
inline bool WaitButton(const std::vector<const Input*>& devs, int ms, const std::vector<Control>& taken, Env& env,
                       Control& out) {
    env.Update();
    std::vector<std::array<bool, kButtons>> was(devs.size());
    for (size_t d = 0; d < devs.size(); ++d) {
        for (int i = 0; i < devs[d]->Buttons() && i < kButtons; ++i) was[d][size_t(i)] = devs[d]->Button(i);
    }
    const int64_t t0 = env.NowMs();
    while (env.NowMs() - t0 < ms) {
        env.Update();
        for (size_t d = 0; d < devs.size(); ++d) {
            for (int i = 0; i < devs[d]->Buttons() && i < kButtons; ++i) {
                if (was[d][size_t(i)] || !devs[d]->Button(i)) continue;
                const Control c{int(d), i};
                if (std::find(taken.begin(), taken.end(), c) != taken.end()) continue;
                const int64_t t1 = env.NowMs();
                while (devs[d]->Button(i) && env.NowMs() - t1 < 2500) {
                    env.Update();
                    env.Sleep(5);
                }
                out = c;
                return true;
            }
        }
        env.Sleep(5);
    }
    return false;
}

// ---------------------------------------------------------------------------
// wheel_profiles.ini
// ---------------------------------------------------------------------------

// The file's text with `key = value` set in [section], every other line kept. The section is added when the file
// has none.
inline std::string SetKey(const std::string& text, const std::string& section, const std::string& key,
                          const std::string& value) {
    auto trim = [](std::string s) {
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
    std::vector<std::string> lines;
    for (size_t at = 0; at < text.size();) {
        size_t nl = text.find('\n', at);
        if (nl == std::string::npos) nl = text.size();
        lines.push_back(text.substr(at, nl - at));
        if (!lines.back().empty() && lines.back().back() == '\r') lines.back().pop_back();
        at = nl + 1;
    }
    const std::string header = "[" + lower(section) + "]";
    const std::string line = key + " = " + value;
    bool inside = false, done = false, have = false;
    size_t last = 0;  // the last line of the section that says something
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string t = trim(lines[i]);
        if (!t.empty() && t.front() == '[' && t.back() == ']') {
            inside = lower(t) == header;
            if (inside) {
                have = true;
                last = i;
            }
            continue;
        }
        if (!inside || t.empty()) continue;
        last = i;
        const size_t eq = t.find('=');
        if (t[0] != '#' && t[0] != ';' && eq != std::string::npos && lower(trim(t.substr(0, eq))) == key) {
            lines[i] = line;
            done = true;
        }
    }
    if (!done) {
        if (have) {
            lines.insert(lines.begin() + std::ptrdiff_t(last + 1), line);
        } else {
            if (!lines.empty() && !trim(lines.back()).empty()) lines.push_back("");
            lines.push_back("[" + section + "]");
            lines.push_back(line);
        }
    }
    std::string out;
    for (const std::string& l : lines) out += l + "\n";
    return out;
}

}  // namespace larecomp::wheel::multi
