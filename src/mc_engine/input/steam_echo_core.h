#pragma once
//
// A Steam Controller (or a Steam Deck in desktop mode) that the game reads directly is heard twice: Steam's
// desktop layout also turns its presses into keys and mouse buttons, so the right trigger is the gas and a left
// click, the D-pad is the D-pad and the arrow keys, and so on. This is the rule that tells such an echo from a
// real key or click. Pure; steam_echo_test.cpp checks it without a pad or the game, steam_echo.cpp feeds it.
//
// A key or button that goes down while a control of such a pad is held, or moved just before, is an echo: it is
// swallowed, with its repeats and its release. Steam's event normally comes after the pad's own, because the
// pads are brought up to date before a key is judged. Should it come first all the same, the press of the pad
// that follows within kEchoBeforeMs takes the key back: it stops being down, its release still goes through.
// Nothing else is touched: with no control of such a pad in use, keys and clicks are as they were, and mouse
// movement and the wheel are never looked at.

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace larecomp::input {

inline constexpr int64_t kEchoAfterMs = 100;  // an echo can trail the pad's last change by this
inline constexpr int64_t kEchoBeforeMs = 30;  // and can lead the pad's press by this

// Valve's own pads as they are, not the virtual pad Steam Input makes of any pad (28DE:11FF; on Windows that one
// shows as 045E:028E).
inline bool IsDirectValvePad(uint16_t vendor, uint16_t product) { return vendor == 0x28DE && product != 0x11FF; }

// A stick or a trigger counts as in use beyond these (of 32767), and as let go again below the second.
inline constexpr int kEchoStickOn = 8000, kEchoStickOff = 6000;
inline constexpr int kEchoTriggerOn = 2000, kEchoTriggerOff = 1000;

class SteamEchoGate {
 public:
  static constexpr int kControls = 64;  // buttons from 0, axes from kFirstAxis
  static constexpr int kFirstAxis = 48;

  // Key ids as kbm_input.h numbers them: 1 .. 254, the mouse buttons among them.
  // A control of a direct pad is now held or not. Returns the keys this takes back (usually none).
  std::vector<int> Control(uint32_t pad, int control, bool held, int64_t now) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<int> back;
    if (control < 0 || control >= kControls) return back;
    Pad* p = Find(pad, held);
    if (!p) return back;
    const uint64_t bit = uint64_t(1) << control;
    if (((p->held & bit) != 0) == held) return back;
    p->held ^= bit;
    changed_ms_ = now;
    if (!held) return back;
    for (Recent& r : recent_) {
      if (r.id == 0 || now - r.at > kEchoBeforeMs) continue;
      if (Valid(r.id)) {
        muted_[r.id] = Muted::Repeats;
        back.push_back(r.id);
      }
      r.id = 0;
    }
    return back;
  }

  // A stick's or a trigger's value, with the hysteresis above.
  std::vector<int> Axis(uint32_t pad, int axis, int value, bool trigger, int64_t now) {
    const int control = kFirstAxis + axis;
    const int magnitude = value < 0 ? -value : value;
    const bool was = Held(pad, control);
    const bool held = magnitude >= (was ? (trigger ? kEchoTriggerOff : kEchoStickOff) : (trigger ? kEchoTriggerOn : kEchoStickOn));
    return Control(pad, control, held, now);
  }

  // The pad was unplugged: nothing of it is held.
  void PadGone(uint32_t pad) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (Pad& p : pads_) {
      if (p.used && p.id == pad) p = Pad();
    }
  }

  // A key or mouse button went down (`repeat`: the OS repeating a held key). True: swallow it.
  bool KeyDown(int id, bool repeat, int64_t now) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!Valid(id)) return false;
    if (repeat) return muted_[id] != Muted::No;  // what was swallowed or taken back stays so; a real held key goes on
    muted_[id] = Muted::No;
    if (Busy(now)) {
      muted_[id] = Muted::All;
      return true;
    }
    recent_[next_recent_] = {id, now};
    next_recent_ = (next_recent_ + 1) % recent_.size();
    return false;
  }

  // It was released. True: swallow it (its press was never heard).
  bool KeyUp(int id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!Valid(id)) return false;
    const Muted was = muted_[id];
    muted_[id] = Muted::No;
    return was == Muted::All;
  }

 private:
  enum class Muted : uint8_t { No, Repeats, All };
  struct Pad {
    bool used = false;
    uint32_t id = 0;
    uint64_t held = 0;
  };
  struct Recent {
    int id = 0;
    int64_t at = 0;
  };

  static bool Valid(int id) { return id > 0 && id < 255; }

  bool Busy(int64_t now) const {
    for (const Pad& p : pads_) {
      if (p.used && p.held != 0) return true;
    }
    return now - changed_ms_ <= kEchoAfterMs;
  }

  Pad* Find(uint32_t id, bool add) {
    for (Pad& p : pads_) {
      if (p.used && p.id == id) return &p;
    }
    if (!add) return nullptr;
    for (Pad& p : pads_) {
      if (!p.used) {
        p = {true, id, 0};
        return &p;
      }
    }
    return nullptr;
  }

  bool Held(uint32_t pad, int control) {
    std::lock_guard<std::mutex> lock(mutex_);
    const Pad* p = Find(pad, false);
    return p && control >= 0 && control < kControls && (p->held & (uint64_t(1) << control)) != 0;
  }

  std::mutex mutex_;
  std::array<Pad, 8> pads_{};
  std::array<Muted, 256> muted_{};
  std::array<Recent, 8> recent_{};
  size_t next_recent_ = 0;
  int64_t changed_ms_ = -1'000'000'000LL;
};

}  // namespace larecomp::input
