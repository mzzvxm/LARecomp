#pragma once
//
// Timed controller input for the Director and the Start press for --join_server.
// The SDK supplies a neutral idle state for user 0 when no controller is attached.
//
// It is put in AFTER the active-device rules have looked at the pad (the scope is constructed before InputActivityScope, so its destructor
// runs after that one's): a press the program made is not a controller's input, and must not turn a keyboard player's glyphs into the Xbox
// set. Failed polls stay failed, including the "not connected" window that lets the game pause after a real controller is removed.
//
// Pure apart from the memory write: the clock is handed in and the guest memory is a plain byte pointer, so join_server_core_test.cpp checks
// it without a game.
//
#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>

namespace larecomp::input {

constexpr uint16_t kXInputStart = 0x0010;  // XINPUT_GAMEPAD_START
constexpr uint16_t kXInputB = 0x2000;      // XINPUT_GAMEPAD_B

struct SyntheticPadState {
    uint16_t buttons = 0;
    std::optional<uint8_t> lt, rt;
    std::optional<int16_t> lx, ly, rx, ry;
};

// Hold for at least six successful polls and the requested time, whichever ends later.
// The game checks for a press once per update, which can span several polls.
class SyntheticPad {
public:
    static constexpr int kMinPolls = 6;
    static constexpr int64_t kStartMs = 120;

    // The join flow can restart the Start press.
    void Request(int64_t now_ms) {
        const std::lock_guard lock(mutex_);
        BeginHold(now_ms + kStartMs, {.buttons = kXInputStart});
    }

    // Director commands wait for a successful poll to see the release before starting another hold.
    bool TryRequest(int64_t now_ms, int64_t hold_ms, const SyntheticPadState& state) {
        const std::lock_guard lock(mutex_);
        if (Pending()) return false;
        BeginHold(now_ms + hold_ms, state);
        return true;
    }

    // A scene ends this hold by update count instead of wall-clock time.
    bool TrySceneRequest(const SyntheticPadState& state) {
        const std::lock_guard lock(mutex_);
        if (Pending()) return false;
        BeginHold(std::numeric_limits<int64_t>::max(), state);
        scene_owned_ = true;
        return true;
    }

    void CancelSceneRequest() {
        const std::lock_guard lock(mutex_);
        if (!scene_owned_) return;
        scene_owned_ = false;
        polls_left_ = 0;
        pending_.store(false, std::memory_order_release);
    }

    // One successful poll of user 0.
    std::optional<SyntheticPadState> OnPoll(int64_t now_ms) {
        const std::lock_guard lock(mutex_);
        if (!Pending()) return std::nullopt;
        if (polls_left_ > 0) {
            --polls_left_;
            return state_;
        }
        if (now_ms < until_ms_) return state_;
        pending_.store(false, std::memory_order_release);
        return std::nullopt;
    }

    // Idle polls can skip both the lock and the clock.
    bool Pending() const { return pending_.load(std::memory_order_acquire); }

    // Whether OnPoll would return held input without consuming a poll.
    bool Held(int64_t now_ms) const {
        const std::lock_guard lock(mutex_);
        return Pending() && (polls_left_ > 0 || now_ms < until_ms_);
    }
    int Requests() const {
        const std::lock_guard lock(mutex_);
        return requests_;
    }

    // The packet number a held poll carries: a counter that goes up with each one, far from the small numbers the SDK's own state has, so
    // that a game that skips a state whose packet number did not change sees every one of ours as new.
    uint32_t NextPacket() { return 0x7F000000u + (packet_.fetch_add(1, std::memory_order_relaxed) & 0x00FFFFFFu); }

private:
    void BeginHold(int64_t until_ms, const SyntheticPadState& state) {
        scene_owned_ = false;
        state_ = state;
        until_ms_ = until_ms;
        polls_left_ = kMinPolls;
        ++requests_;
        pending_.store(true, std::memory_order_release);
    }

    mutable std::mutex mutex_;
    SyntheticPadState state_;
    int polls_left_ = 0;
    int64_t until_ms_ = 0;
    int requests_ = 0;
    bool scene_owned_ = false;
    std::atomic<bool> pending_{false};
    std::atomic<uint32_t> packet_{1};
};

// One tick per scene update. Cancellation never releases a Director-owned hold.
class ScenePadHold {
public:
    bool Begin(SyntheticPad& pad, unsigned updates, const SyntheticPadState& state) {
        if (!updates || remaining_ || !pad.TrySceneRequest(state)) return false;
        remaining_ = updates;
        return true;
    }
    void Tick(SyntheticPad& pad) {
        if (remaining_ && --remaining_ == 0) pad.CancelSceneRequest();
    }
    void Cancel(SyntheticPad& pad) {
        remaining_ = 0;
        pad.CancelSceneRequest();
    }
private:
    unsigned remaining_ = 0;
};

inline SyntheticPad& Synthetic() {
    static SyntheticPad s;
    return s;
}

inline int64_t SyntheticNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Asks for a press of Start (any thread). It reaches the game with its next polls of user 0.
inline void PressPadStart() { Synthetic().Request(SyntheticNowMs()); }

// XINPUT_STATE in guest memory: packet, buttons, two byte triggers, then four signed stick axes.
inline void PutPadInState(uint8_t* base, uint32_t state, uint32_t packet, const SyntheticPadState& pad) {
    uint8_t* s = base + state;
    s[0] = uint8_t(packet >> 24);
    s[1] = uint8_t(packet >> 16);
    s[2] = uint8_t(packet >> 8);
    s[3] = uint8_t(packet);
    const uint16_t buttons = uint16_t(((s[4] << 8) | s[5]) | pad.buttons);
    s[4] = uint8_t(buttons >> 8);
    s[5] = uint8_t(buttons);
    if (pad.lt) s[6] = *pad.lt;
    if (pad.rt) s[7] = *pad.rt;
    const auto write_axis = [s](int offset, std::optional<int16_t> axis) {
        if (!axis) return;
        const uint16_t bits = uint16_t(*axis);
        s[offset] = uint8_t(bits >> 8);
        s[offset + 1] = uint8_t(bits);
    };
    write_axis(8, pad.lx);
    write_axis(10, pad.ly);
    write_axis(12, pad.rx);
    write_axis(14, pad.ry);
}

// The SDK maps the "any user" index 0xFF to user 0.
inline bool ApplySyntheticPad(SyntheticPad& press, int64_t now_ms, uint8_t* base, uint32_t user, uint32_t state, uint64_t result) {
    if (state == 0 || base == nullptr || result != 0) return false;
    const uint32_t u = user & 0xFF;
    if (u != 0 && u != 0xFF) return false;
    const auto pad = press.OnPoll(now_ms);
    if (!pad) return false;
    PutPadInState(base, state, press.NextPacket(), *pad);
    return true;
}

// On the stack of the XamInputGetState wrapper (wheel/wheel_fake.cpp), constructed BEFORE InputActivityScope: the destructors run in the
// opposite order, so this one runs when the activity rules have already looked at the state the game is about to read.
class SyntheticPadScope {
public:
    SyntheticPadScope(uint8_t* base, uint32_t user, uint32_t state, uint64_t& result, bool* applied = nullptr)
        : base_(base), user_(user), state_(state), result_(result), applied_(applied) {}
    ~SyntheticPadScope() {
        if (!Synthetic().Pending()) return;  // the common poll: nobody asked for a press, or the last one is over
        const bool applied = ApplySyntheticPad(Synthetic(), SyntheticNowMs(), base_, user_, state_, result_);
        if (applied_) *applied_ = applied;
    }
    SyntheticPadScope(const SyntheticPadScope&) = delete;
    SyntheticPadScope& operator=(const SyntheticPadScope&) = delete;

private:
    uint8_t* base_;
    uint32_t user_;
    uint32_t state_;
    uint64_t& result_;
    bool* applied_;
};

}  // namespace larecomp::input
