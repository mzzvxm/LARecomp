#pragma once
// ===========================================================================
// The window and input events of rexglue 0.11's UI system, for LARecomp's own consumers
// ===========================================================================
// 0.10 let any code add a rex::ui::WindowInputListener (layer 0: it never marks an event handled, and the ImGui
// overlays above it get first refusal) and a rex::ui::WindowListener to the window: cursor_hide, map_mouse,
// mouse_look, input_state and keyboard_native each did. 0.11's IUISystem::AddEventListener does the same job (one
// IUIEventListener per caller, events on the UI thread, held back from the listeners while an overlay wants the
// keyboard or the mouse), but its guard must be destroyed before the UI system is, and these consumers live in
// statics that outlive it. So LarecompApp registers ONE listener (its own, a ScopeGuard it lets go in OnShutdown)
// and fans every event out through this table; a consumer adds a plain function, from any thread, once.
//
// Both kinds of event arrive on the UI thread. A handler must not block and must not call back into the UI
// system's listener list. The input events are the ones the UI system gives listeners: key and mouse events that no
// overlay holds (an overlay that wants the keyboard keeps the typing from the game; one that wants the mouse keeps
// motion, button-down and wheel). Key-up and button-up always arrive (the UI system does the same).
// ===========================================================================

#include <array>
#include <atomic>
#include <mutex>

#include <rex/input_keys.h>
#include <rex/ui/ui_event.h>
#include "mc_engine/menus/keyboard_capture.h"

namespace larecomp::uievents {

using InputHandler = void (*)(rex::InputEvent& event);
using WindowHandler = void (*)(const rex::ui::UIEvent& event);
// Focus gained (true) or lost (false), told once the UI system has recorded it. The window event itself (kFocus) carries
// no direction, and IUISystem::IsFocused() still has the old value while the listeners run (the UI system tells its
// listeners first, then updates), so LarecompApp posts the answer to the UI thread and calls these from there.
using FocusHandler = void (*)(bool focused);

namespace detail {

template <typename Fn>
struct Table {
  static constexpr int kMax = 16;
  std::mutex mutex;
  std::array<Fn, kMax> slots{};
  std::atomic<int> count{0};

  bool Add(Fn fn) {
    if (!fn) return false;
    std::lock_guard<std::mutex> lock(mutex);
    const int n = count.load(std::memory_order_relaxed);
    for (int i = 0; i < n; ++i) {
      if (slots[size_t(i)] == fn) return true;  // already there: adding twice is not an error
    }
    if (n >= kMax) return false;
    slots[size_t(n)] = fn;
    count.store(n + 1, std::memory_order_release);
    return true;
  }
};

// Never destroyed: a thread may still be inside a handler at exit, like the tables of input_state.cpp.
inline Table<InputHandler>& Inputs() {
  static Table<InputHandler>* table = new Table<InputHandler>();
  return *table;
}
inline Table<WindowHandler>& Windows() {
  static Table<WindowHandler>* table = new Table<WindowHandler>();
  return *table;
}
inline Table<FocusHandler>& Focuses() {
  static Table<FocusHandler>* table = new Table<FocusHandler>();
  return *table;
}
inline thread_local bool capture_delivery = false;
inline std::atomic<bool (*)(rex::InputEvent&)> input_filter{nullptr};

}  // namespace detail

// Any thread. False when the table is full (16 handlers).
inline bool AddInputHandler(InputHandler fn) { return detail::Inputs().Add(fn); }
inline bool AddWindowHandler(WindowHandler fn) { return detail::Windows().Add(fn); }
inline bool AddFocusHandler(FocusHandler fn) { return detail::Focuses().Add(fn); }
inline bool IsCaptureDelivery() { return detail::capture_delivery; }
// One filter, asked before the binding capture and every listener; true = the event is nobody's (input/steam_echo.cpp).
inline void SetInputFilter(bool (*fn)(rex::InputEvent&)) { detail::input_filter.store(fn, std::memory_order_release); }

// UI thread, from LarecompApp's IUIEventListener.
inline void DispatchInput(rex::InputEvent& event) {
  if (const auto filter = detail::input_filter.load(std::memory_order_acquire); filter && filter(event)) {
    event.handled = true;
    return;
  }
  // Give a binding capture first refusal, before the game's mouse and key
  // listeners or SDK shortcuts see the same press.
  using Type = rex::InputEvent::Type;
  auto& gate = keyboard_menu::capture_gate();
  int id = 0;
  bool down = false;
  bool pulse = false;
  bool capture_delivery = false;
  switch (event.type) {
    case Type::kKeyDown: id = int(event.key); down = true; break;
    case Type::kKeyUp: id = int(event.key); break;
    case Type::kButtonDown:
    case Type::kButtonUp:
      down = event.type == Type::kButtonDown;
      switch (event.button) {
        case rex::MouseButton::kLeft: id = 1; break;
        case rex::MouseButton::kRight: id = 2; break;
        case rex::MouseButton::kMiddle: id = 4; break;
        case rex::MouseButton::kX1: id = 5; break;
        case rex::MouseButton::kX2: id = 6; break;
        default: break;
      }
      break;
    case Type::kWheel:
      if (event.scroll_y != 0) { id = event.scroll_y > 0 ? 7 : 10; down = true; pulse = true; }
      break;
    default: break;
  }
  if (id) {
    const bool consumed = gate.event(id, down, event.repeat);
    if (pulse) gate.event(id, false, false);
    if (consumed) {
      event.handled = true;
      // A left click may select the capture prompt's own controls. The
      // keyboard latch skips handled input; menu_mouse performs its normal
      // hit test and can send the form its synthetic accept.
      if (id != 1) return;
      capture_delivery = true;
    }
  }
  const bool previous_capture_delivery = detail::capture_delivery;
  detail::capture_delivery = capture_delivery;
  auto& table = detail::Inputs();
  const int n = table.count.load(std::memory_order_acquire);
  for (int i = 0; i < n; ++i) table.slots[size_t(i)](event);
  detail::capture_delivery = previous_capture_delivery;
}
inline void DispatchWindow(const rex::ui::UIEvent& event) {
  auto& table = detail::Windows();
  const int n = table.count.load(std::memory_order_acquire);
  for (int i = 0; i < n; ++i) table.slots[size_t(i)](event);
}
inline void DispatchFocus(bool focused) {
  if (!focused) keyboard_menu::capture_gate().focus_lost();
  auto& table = detail::Focuses();
  const int n = table.count.load(std::memory_order_acquire);
  for (int i = 0; i < n; ++i) table.slots[size_t(i)](focused);
}

}  // namespace larecomp::uievents
