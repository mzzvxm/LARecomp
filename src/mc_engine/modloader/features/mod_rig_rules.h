#pragma once
//
// The part of the mod rig (mod_rig.cpp) that needs no game: the input expressions a rig file may write,
// the smoothing of their values, and the math that poses one bone matrix.
//
// A matrix here is the game's: four rows of xyzw floats, rows 0..2 the bone's axes and row 3 its position,
// a vector on the left (v' = v * M). Only the twelve xyz entries are read or written; the w lanes of the
// game's matrices are not used by it and may hold anything.

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mc::modrig {

// What a car is doing, in the terms a rig file uses.
struct Inputs {
    float throttle = 0;  // 0..1
    float brake = 0;     // 0..1
    float handbrake = 0; // 0..1
    float steer = 0;     // -1..1, the sign the car's physics holds
    float speed = 0;     // m/s, never negative
    float nos = 0;       // 0 or 1, nitrous burning
    float time = 0;      // game seconds
    float since_nos = 1e6f;  // seconds since nitrous last started burning; very large before the first time
    float random = 0;        // 0..1, a new one every update
};

// ── expressions ──────────────────────────────────────────────────────
//
// Numbers, the names above, + - * / and parentheses, and
//   min(a,b) max(a,b) abs(a) clamp(x,lo,hi) step(edge,x) mix(a,b,t)
// step is 1 where x >= edge and 0 below it. Derived names: steer_left, steer_right (0..1), speed_mph.
// A file may name values of its own ([[value]]); an expression reads those declared before it.
// Compiled once into a postfix program, so a frame never parses text.

class Expression {
public:
    // False with a message when the text is not an expression; *this is then the constant 0.
    bool Parse(std::string_view text, std::string& error, const std::vector<std::string>* values = nullptr) {
        values_ = values;
        ops_.clear();
        text_ = text;
        at_ = 0;
        error_.clear();
        depth_ = 0;
        Sum();
        Skip();
        if (error_.empty() && at_ != text_.size()) Fail("unexpected text");
        if (error_.empty() && StackNeeded() > kStack) Fail("expression too deep");
        values_ = nullptr;
        if (!error_.empty()) {
            error = error_ + " in \"" + std::string(text) + "\"";
            ops_.clear();
            return false;
        }
        return true;
    }

    // Never NaN or infinite: a division by zero or an overflow reads 0.
    float Evaluate(const Inputs& in, const float* values = nullptr) const {
        std::array<float, kStack> stack{};
        size_t top = 0;
        for (const Op& op : ops_) {
            switch (op.code) {
                case Code::kNumber: stack[top++] = op.value; continue;
                case Code::kName: stack[top++] = Read(op.name, in); continue;
                case Code::kValue: stack[top++] = values ? values[size_t(op.value)] : 0.0f; continue;
                case Code::kNegate: stack[top - 1] = -stack[top - 1]; continue;
                case Code::kAbs: stack[top - 1] = std::fabs(stack[top - 1]); continue;
                default: break;
            }
            if (op.code == Code::kClamp || op.code == Code::kMix) {
                const float c = stack[--top], b = stack[--top], a = stack[top - 1];
                stack[top - 1] = op.code == Code::kClamp ? std::min(std::max(a, b), c) : a + (b - a) * c;
                continue;
            }
            const float b = stack[--top], a = stack[top - 1];
            float r = 0;
            switch (op.code) {
                case Code::kAdd: r = a + b; break;
                case Code::kSub: r = a - b; break;
                case Code::kMul: r = a * b; break;
                case Code::kDiv: r = b != 0 ? a / b : 0; break;
                case Code::kMin: r = std::min(a, b); break;
                case Code::kMax: r = std::max(a, b); break;
                case Code::kStep: r = b >= a ? 1.0f : 0.0f; break;
                default: break;
            }
            stack[top - 1] = r;
        }
        return top == 1 && std::isfinite(stack[0]) ? stack[0] : 0.0f;
    }

private:
    static constexpr size_t kStack = 32;
    static constexpr int kMaxDepth = 24;

    enum class Code : uint8_t { kNumber, kName, kValue, kNegate, kAbs, kAdd, kSub, kMul, kDiv, kMin, kMax, kStep, kClamp, kMix };
    enum class Name : uint8_t { kThrottle, kBrake, kHandbrake, kSteer, kSteerLeft, kSteerRight, kSpeed, kSpeedMph, kNos, kTime, kSinceNos, kRandom };
    struct Op {
        Code code;
        Name name = Name::kThrottle;
        float value = 0;
    };

    // The most values Evaluate holds at once while it runs this program.
    size_t StackNeeded() const {
        size_t top = 0, most = 0;
        for (const Op& op : ops_) {
            if (op.code == Code::kNumber || op.code == Code::kName || op.code == Code::kValue) most = std::max(most, ++top);
            else if (op.code == Code::kClamp || op.code == Code::kMix) top -= 2;
            else if (op.code != Code::kNegate && op.code != Code::kAbs) top -= 1;
        }
        return most;
    }

    static float Read(Name name, const Inputs& in) {
        switch (name) {
            case Name::kThrottle: return in.throttle;
            case Name::kBrake: return in.brake;
            case Name::kHandbrake: return in.handbrake;
            case Name::kSteer: return in.steer;
            case Name::kSteerLeft: return std::max(0.0f, -in.steer);
            case Name::kSteerRight: return std::max(0.0f, in.steer);
            case Name::kSpeed: return in.speed;
            case Name::kSpeedMph: return in.speed * 2.2369363f;
            case Name::kNos: return in.nos;
            case Name::kTime: return in.time;
            case Name::kSinceNos: return in.since_nos;
            case Name::kRandom: return in.random;
        }
        return 0;
    }

    void Fail(const char* what) {
        if (error_.empty()) error_ = what;
    }
    void Skip() {
        while (at_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[at_]))) ++at_;
    }
    bool Take(char c) {
        Skip();
        if (at_ < text_.size() && text_[at_] == c) {
            ++at_;
            return true;
        }
        return false;
    }
    void Sum() {
        Product();
        while (error_.empty()) {
            if (Take('+')) {
                Product();
                ops_.push_back({Code::kAdd});
            } else if (Take('-')) {
                Product();
                ops_.push_back({Code::kSub});
            } else {
                return;
            }
        }
    }
    void Product() {
        Value();
        while (error_.empty()) {
            if (Take('*')) {
                Value();
                ops_.push_back({Code::kMul});
            } else if (Take('/')) {
                Value();
                ops_.push_back({Code::kDiv});
            } else {
                return;
            }
        }
    }
    void Value() {
        if (++depth_ > kMaxDepth || ops_.size() > 256) {
            Fail("expression too long");
            --depth_;
            return;
        }
        Primary();
        --depth_;
    }
    void Primary() {
        if (!error_.empty()) return;
        if (Take('-')) {
            Value();
            ops_.push_back({Code::kNegate});
            return;
        }
        if (Take('(')) {
            Sum();
            if (!Take(')')) Fail("missing )");
            return;
        }
        Skip();
        if (at_ >= text_.size()) return Fail("value expected");
        const unsigned char c = static_cast<unsigned char>(text_[at_]);
        if (std::isdigit(c) || c == '.') {
            const std::string rest(text_.substr(at_));
            char* end = nullptr;
            const float value = std::strtof(rest.c_str(), &end);
            if (end == rest.c_str() || !std::isfinite(value)) return Fail("bad number");
            at_ += static_cast<size_t>(end - rest.c_str());
            ops_.push_back({Code::kNumber, Name::kThrottle, value});
            return;
        }
        const size_t begin = at_;
        while (at_ < text_.size() && (std::isalnum(static_cast<unsigned char>(text_[at_])) || text_[at_] == '_')) ++at_;
        const std::string_view word = text_.substr(begin, at_ - begin);
        if (word.empty()) return Fail("value expected");
        if (Take('(')) return Call(word);
        static constexpr std::pair<std::string_view, Name> kNames[] = {
            {"throttle", Name::kThrottle},     {"brake", Name::kBrake},
            {"handbrake", Name::kHandbrake},   {"steer", Name::kSteer},
            {"steer_left", Name::kSteerLeft},  {"steer_right", Name::kSteerRight},
            {"speed", Name::kSpeed},           {"speed_mph", Name::kSpeedMph},
            {"nos", Name::kNos},               {"time", Name::kTime},
            {"since_nos", Name::kSinceNos},    {"random", Name::kRandom}};
        for (const auto& [text, name] : kNames) {
            if (word == text) {
                ops_.push_back({Code::kName, name});
                return;
            }
        }
        for (size_t i = 0; values_ && i < values_->size(); ++i) {
            if (word == (*values_)[i]) {
                ops_.push_back({Code::kValue, Name::kThrottle, float(i)});
                return;
            }
        }
        Fail("unknown name");
    }
    void Call(std::string_view word) {
        static constexpr struct {
            std::string_view name;
            Code code;
            int arguments;
        } kCalls[] = {{"abs", Code::kAbs, 1},   {"min", Code::kMin, 2},     {"max", Code::kMax, 2},
                      {"step", Code::kStep, 2}, {"clamp", Code::kClamp, 3}, {"mix", Code::kMix, 3}};
        for (const auto& call : kCalls) {
            if (word != call.name) continue;
            for (int i = 0; i < call.arguments; ++i) {
                if (i && !Take(',')) return Fail("missing ,");
                Sum();
            }
            if (!Take(')')) return Fail("missing )");
            ops_.push_back({call.code});
            return;
        }
        Fail("unknown function");
    }

    std::vector<Op> ops_;
    const std::vector<std::string>* values_ = nullptr;  // while parsing only
    std::string_view text_;
    std::string error_;
    size_t at_ = 0;
    int depth_ = 0;
};

// ── smoothing ────────────────────────────────────────────────────────

struct Smoothing {
    float rise = 0;      // units per second towards a larger magnitude; 0 = no limit
    float fall = 0;      // units per second back; 0 = no limit
    float response = 0;  // exponential approach, 1/s; 0 = off. Used instead of rise/fall when set.
};

// One step of a value towards its target. dt <= 0 (a pause, a repeated update) holds it.
inline float Approach(float value, float target, const Smoothing& s, float dt) {
    if (!(dt > 0)) return value;
    dt = std::min(dt, 0.1f);
    if (s.response > 0) return value + (target - value) * (1.0f - std::exp(-s.response * dt));
    const float rate = std::fabs(target) > std::fabs(value) ? s.rise : s.fall;
    if (!(rate > 0)) return target;
    const float step = rate * dt;
    return value + std::clamp(target - value, -step, step);
}

// ── curves ───────────────────────────────────────────────────────────

// Straight lines between points of increasing input, flat past both ends. No points: the input itself.
// For a part whose travel does not follow its input evenly: a nozzle petal that closes one way down to
// half open and another way below it.
struct Curve {
    std::vector<std::pair<float, float>> points;

    float Map(float x) const {
        if (points.empty()) return x;
        if (x <= points.front().first) return points.front().second;
        for (size_t i = 1; i < points.size(); ++i) {
            if (x > points[i].first) continue;
            const auto& [x0, y0] = points[i - 1];
            const auto& [x1, y1] = points[i];
            return y0 + (y1 - y0) * (x - x0) / (x1 - x0);
        }
        return points.back().second;
    }
};

// ── posing ───────────────────────────────────────────────────────────

using Vec3 = std::array<float, 3>;
using Matrix = std::array<float, 16>;
using Basis = std::array<Vec3, 3>;

enum class Axis : uint8_t { kX, kY, kZ };

inline Basis Rotation(Axis axis, float radians) {
    const float c = std::cos(radians), s = std::sin(radians);
    switch (axis) {
        case Axis::kX: return {{{1, 0, 0}, {0, c, s}, {0, -s, c}}};
        case Axis::kY: return {{{c, 0, -s}, {0, 1, 0}, {s, 0, c}}};
        default: return {{{c, s, 0}, {-s, c, 0}, {0, 0, 1}}};
    }
}

// The same turn about any axis through the origin; `axis` is of length 1.
inline Basis Rotation(const Vec3& axis, float radians) {
    const float c = std::cos(radians), s = std::sin(radians), t = 1 - c;
    const float x = axis[0], y = axis[1], z = axis[2];
    return {{{c + t * x * x, t * x * y + s * z, t * x * z - s * y},
             {t * x * y - s * z, c + t * y * y, t * y * z + s * x},
             {t * x * z + s * y, t * y * z - s * x, c + t * z * z}}};
}

inline Basis Scaling(float factor) { return {{{factor, 0, 0}, {0, factor, 0}, {0, 0, factor}}}; }

// Applies `local` to the bone in its own space, about the point `pivot` of that space:
// v' = ((v - pivot) * local + pivot) * M. So the pivot stays where it was.
inline void ApplyLocal(Matrix& m, const Basis& local, const Vec3& pivot) {
    Vec3 shift{};
    for (int q = 0; q < 3; ++q) {
        shift[q] = pivot[q];
        for (int k = 0; k < 3; ++k) shift[q] -= pivot[k] * local[k][q];
    }
    Matrix out = m;
    for (int r = 0; r < 3; ++r) {
        for (int k = 0; k < 3; ++k) {
            out[r * 4 + k] = local[r][0] * m[k] + local[r][1] * m[4 + k] + local[r][2] * m[8 + k];
        }
    }
    for (int k = 0; k < 3; ++k) out[12 + k] = m[12 + k] + shift[0] * m[k] + shift[1] * m[4 + k] + shift[2] * m[8 + k];
    m = out;
}

// The bone put at `rest` of the car's space, unturned: the car's root matrix moved to that point.
// For a bone whose live pose the game animates for its own use (a gauge needle's clip).
inline Matrix AtRest(const Matrix& root, const Vec3& rest) {
    Matrix out = root;
    for (int k = 0; k < 3; ++k) out[12 + k] = root[12 + k] + rest[0] * root[k] + rest[1] * root[4 + k] + rest[2] * root[8 + k];
    return out;
}

inline bool Finite(const Matrix& m) {
    for (int r = 0; r < 4; ++r)
        for (int k = 0; k < 3; ++k)
            if (!std::isfinite(m[r * 4 + k])) return false;
    return true;
}

}  // namespace mc::modrig
