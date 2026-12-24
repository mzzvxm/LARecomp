#pragma once
//
// A Steam Controller (or a Steam Deck in desktop mode) that the game reads directly is heard twice: Steam's
// desktop layout also turns its presses into keys and mouse buttons, so the right trigger is the gas and a left
// click, the D-pad is the D-pad and the arrow keys, and so on. This is the rule that tells such an echo from a
// real key or click. Pure; steam_echo_test.cpp checks it without a pad or the game, steam_echo.cpp feeds it.
//
// A key or button that goes down just after a control of such a pad changed is an echo: it is swallowed, with its
// repeats and its release. Steam sends its key when a control crosses a threshold of Steam's own, so every real
// movement of a stick or trigger counts, and a control held still does not: a gas trigger held for a race, or a
// stick resting off centre, leaves the keyboard alone. Steam's event normally comes after the pad's own, because
// the pads are brought up to date before a key is judged. Should it come first all the same, the press of the pad
// that follows within kEchoBeforeMs takes the key back: it stops being down, its release still goes through.
// Nothing else is touched: keys and clicks away from such a pad's changes are as they were, and mouse movement and
// the wheel are never looked at.

#include <algorithm>
#include <array>
#include <atomic>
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

// A stick or a trigger has moved when it leaves a band this wide on either side (of 32767, about 3 percent) around
// where it was; the band is dragged along, so a movement in one direction counts at every step, however slow, while
// the noise of a control at rest, up to twice this from end to end, never does.
inline constexpr int kEchoMove = 1000;

// A stick or a trigger counts as pressed beyond these, and as let go again below the second: the press that can
// take back a key that arrived just before it.
inline constexpr int kEchoStickOn = 8000, kEchoStickOff = 6000;
inline constexpr int kEchoTriggerOn = 2000, kEchoTriggerOff = 1000;

// The direct Valve pads plugged in. Any() is one atomic load: with none, no key costs anything more.
class DirectPads {
 public:
  void Add(uint32_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (std::find(ids_.begin(), ids_.end(), id) == ids_.end()) ids_.push_back(id);
    count_.store(static_cast<int>(ids_.size()), std::memory_order_release);
  }
  void Remove(uint32_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::erase(ids_, id);
    count_.store(static_cast<int>(ids_.size()), std::memory_order_release);
  }
  bool Any() const { return count_.load(std::memory_order_acquire) != 0; }
  bool Has(uint32_t id) const {
    if (!Any()) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    return std::find(ids_.begin(), ids_.end(), id) != ids_.end();
  }

 private:
  mutable std::mutex mutex_;
  std::vector<uint32_t> ids_;
  std::atomic<int> count_{0};
};

class SteamEchoGate {
 public:
  static constexpr int kControls = 64;  // buttons from 0, axes from kFirstAxis
  static constexpr int kFirstAxis = 48;
  static constexpr int kAxes = kControls - kFirstAxis;

  // Key ids as kbm_input.h numbers them: 1 .. 254, the mouse buttons among them.
  // A button of a direct pad went down or up. Returns the keys this takes back (usually none).
  std::vector<int> Button(uint32_t pad, int button, bool down, int64_t now) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (button < 0 || button >= kFirstAxis) return {};
    Pad* p = Find(pad);
    if (!p || !Set(*p, button, down)) return {};
    changed_ms_ = now;
    return down ? TakeBack(now) : std::vector<int>();
  }

  // A stick's or a trigger's value.
  std::vector<int> Axis(uint32_t pad, int axis, int value, bool trigger, int64_t now) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (axis < 0 || axis >= kAxes) return {};
    Pad* p = Find(pad);
    if (!p) return {};
    int& from = p->axis[axis];
    const bool moved = value > from + kEchoMove || value < from - kEchoMove;
    if (moved) {
      from = value > from ? value - kEchoMove : value + kEchoMove;
      changed_ms_ = now;
    }
    const int control = kFirstAxis + axis;
    const int magnitude = value < 0 ? -value : value;
    const bool was = (p->held & (uint64_t(1) << control)) != 0;
    const bool held = magnitude >= (was ? (trigger ? kEchoTriggerOff : kEchoStickOff) : (trigger ? kEchoTriggerOn : kEchoStickOn));
    return Set(*p, control, held) && held && moved ? TakeBack(now) : std::vector<int>();
  }

  // The pad was unplugged.
  void PadGone(uint32_t pad) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (Pad& p : pads_) {
      if (p.used && p.id == pad) p = Pad();
    }
  }

  // A key or mouse button went down (`repeat`: the OS repeating a held key). True: swallow it. With `judging`
  // false (no direct pad, or the rule switched off) a new press is never swallowed, and it forgets what an earlier
  // one of the same key left behind, such as a release that was never heard.
  bool KeyDown(int id, bool repeat, int64_t now, bool judging = true) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!Valid(id)) return false;
    if (repeat) return muted_[id] != Muted::No;  // what was swallowed or taken back stays so; a real held key goes on
    muted_[id] = Muted::No;
    if (!judging) return false;
    if (now - changed_ms_ <= kEchoAfterMs) {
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
    std::array<int, kAxes> axis{};  // the middle of each axis's band (kEchoMove)
  };
  struct Recent {
    int id = 0;
    int64_t at = 0;
  };

  static bool Valid(int id) { return id > 0 && id < 255; }

  // Records the state of a control; true when it changed.
  static bool Set(Pad& p, int control, bool held) {
    const uint64_t bit = uint64_t(1) << control;
    if (((p.held & bit) != 0) == held) return false;
    p.held ^= bit;
    return true;
  }

  // The keys that went down just before a press: they were its echo.
  std::vector<int> TakeBack(int64_t now) {
    std::vector<int> back;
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

  Pad* Find(uint32_t id) {
    for (Pad& p : pads_) {
      if (p.used && p.id == id) return &p;
    }
    for (Pad& p : pads_) {
      if (!p.used) {
        p = Pad();
        p.used = true;
        p.id = id;
        return &p;
      }
    }
    return nullptr;
  }

  std::mutex mutex_;
  std::array<Pad, 8> pads_{};
  std::array<Muted, 256> muted_{};
  std::array<Recent, 8> recent_{};
  size_t next_recent_ = 0;
  int64_t changed_ms_ = -1'000'000'000LL;
};

}  // namespace larecomp::input
