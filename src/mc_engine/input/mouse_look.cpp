// Mouse look, the runtime half: see mouse_look.h for the design and mouse_look_core.h for the rules.
#include "mouse_look.h"
#include "mouse_look_core.h"

#ifndef REXGLUE_HAS_XEO3_TARGET

#include <atomic>
#include <chrono>
#include <cstdint>

#include "settings/larecomp_settings.h"
#include <rex/hid/input_system.h>
#include <rex/input_keys.h>
#include <rex/ui/ui_event.h>

#include "adaptive_triggers.h"
#include "input_state.h"
#include "mc_engine/keyboard_native.h"
#include "mc_engine/core/logging.h"
#include "mc_engine/gameplay/cutscene_gallery.h"
#include "map_mouse.h"
#include "menu_mouse.h"
#include "mc_engine/sdk_access.h"
#include "mc_engine/ui_events.h"
#include "mc_engine/online/server_browser/browser_ui.h"
#include "mc_engine/ui/imgui_theme.h"
#include "mc_engine/ui/settings.h"

namespace larecomp::mouselook {
namespace {

using Clock = std::chrono::steady_clock;

// Never 0: 0 means "never" in the stamps below.
int64_t NowMs() {
  static const Clock::time_point start = Clock::now();
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count() + 1000;
}

constexpr int64_t kWantFreshMs = 250;
constexpr int kMaxModeLines = 400;

std::atomic<int64_t> g_want_ms[2] = {{0}, {0}};  // when each client last asked
std::atomic<bool> g_drag_on{false};   // the gate is on because of a menu drag: the deltas are the drag's, not the look's
std::atomic<int32_t> g_drag_axes{0};  // rx in the low 16 bits, ry in the high ones
DragStick g_drag_stick;               // game thread
int64_t g_drag_last_ms = 0;
DeltaSum g_capture_motion;
DeltaSum g_virtual_look_motion;
DeltaSum g_turn_motion;                  // the drag's counts, for TakeDragTurn
std::atomic<int64_t> g_turn_taken_ms{0};  // when a camera last asked for them
DragTurn g_turn;                          // camera thread
constexpr int64_t kTurnClaimMs = 200;     // a camera that asked this recently still owns the drag
std::atomic<bool> g_device_alone{false};  // DeviceAloneIsAway
int64_t g_device_alone_ms = 0;            // game thread
std::atomic<bool> g_virtual_look{false};  // road look driven by the unfocused-window capture (a test)
bool g_capture_listening = false;     // game thread
std::atomic<int64_t> g_look_wake_ns{0};  // when the road look last saw a real turn (NoteLookWake)

void OnCaptureMotion(rex::InputEvent& event) {
  auto* ui = larecomp::sdk::UI();
  if (event.type == rex::InputEvent::Type::kMotion && ui && !ui->IsFocused() &&
      larecomp::MenuMouseCaptureFocus(false)) g_capture_motion.Add(event.dx, event.dy);
}

Gate g_gate;  // game thread only
std::atomic<bool> g_keep_view{false};
bool g_logged_want = false;
bool g_logged_cutscene = false;
Why g_logged_why = Why::Off;
int g_mode_lines = 0;
// The pointer mode this file asked for (game thread). The input system keeps the raw counts of a locked pointer
// (IInputSystem::TakeMotion: it sums them only while it considers the pointer locked: asked for, window in front and
// the input captured), and applies the mode on the UI thread; SDL lets go of relative mode when the window loses the
// focus and the UI system does not lock again until the input is captured, so the 0.10 workarounds (a listener that
// summed the motion, a post to the UI thread, a retry after a failed relative mode) are gone. When the host refuses
// relative mode the SDL driver recentres the pointer itself and reports the same dx / dy.
std::atomic<bool> g_locked{false};  // written on the game thread, read by cursor_hide and the camera code

bool Fresh(Client c, int64_t now) {
  const int64_t t = g_want_ms[static_cast<int>(c)].load(std::memory_order_relaxed);
  return t != 0 && now - t <= kWantFreshMs;
}

// The client that gets the deltas: the debug free camera when it asks, else the look.
Client Owner(int64_t now) { return Fresh(Client::DebugCam, now) ? Client::DebugCam : Client::Look; }

// The Director panel holds the pointer all the time it shows (not only over its dock: a human clicks on the ground and drags a car in the picture): with relative mouse mode on, no pointer
// position reaches ImGui and the cursor is hidden, so the panel could not be used with a mouse (2026-11-20, 14 of 15 checks of the first mouse run).
bool OverlayWantsMouse() {
  return mcla::ui::SettingsOpen() || larecomp::ServerBrowserCapturesInput() || mcla::ui::PointerHeldByPanel() || mcla::ui::OverlayWantsMouse();
}

}  // namespace

void Want(Client client) { g_want_ms[static_cast<int>(client)].store(NowMs(), std::memory_order_relaxed); }

void NoteLookWake() {
  const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
  g_look_wake_ns.store(now, std::memory_order_release);
}

bool LookWakeFresh() {
  const int64_t wake = g_look_wake_ns.load(std::memory_order_acquire);
  if (!wake) return false;
  const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
  return LookWakeRecent(now, wake);
}

void MenuDragDiagTick();  // menu_drag_diag.cpp

void Tick() {
  MenuDragDiagTick();
  rex::ui::IUISystem* ui = larecomp::sdk::UI();
  rex::hid::IInputSystem* input = larecomp::sdk::Input();
  if (!ui || !input || !ui->HasWindow()) return;
  if (larecomp::settings::input_test_camera_focus.Get() && !g_capture_listening)
    g_capture_listening = larecomp::uievents::AddInputHandler(&OnCaptureMotion);
  const bool virtual_focus = !ui->IsFocused() && larecomp::MenuMouseCaptureFocus(false);
  float capture_dx = 0.0f, capture_dy = 0.0f;
  g_capture_motion.Take(capture_dx, capture_dy);
  const int64_t now = NowMs();
  const bool look = Fresh(Client::Look, now);
  const bool debug_cam = Fresh(Client::DebugCam, now);

  Facts f;
  f.wanted = look || debug_cam;
  f.focused = ui->IsFocused() || virtual_focus;
  f.overlay = OverlayWantsMouse();
  if (debug_cam) {
    // The debug free-fly camera is a tool: the device, the road and the screens are not its business.
    f.keyboard_mouse = true;
    f.driving = true;
  } else {
    f.keyboard_mouse = larecomp::input::ActiveInput() == larecomp::input::InputDevice::KeyboardMouse;
    f.driving = larecomp::triggers::IsDriving();
    f.cutscene = CutscenePlaying();
    f.menu = larecomp::keyboard::MenuScreenUp() || larecomp::MenuMouseGarageCamera();
    f.phone = larecomp::keyboard::PhoneScreenUp();
    f.map = MapMouseWantsPointer();
    f.drag = larecomp::settings::mouse_menu_drag.Get() && larecomp::MenuMouseDragging() &&
             larecomp::keyboard::MouseDragButtonHeld() && (f.menu || !f.driving);
  }
  if (!debug_cam) g_keep_view.store(f.keyboard_mouse && !f.cutscene, std::memory_order_relaxed);
  {
    bool alone = !debug_cam && OnlyTheDeviceIsAway(f);
    if (alone && f.driving) g_device_alone_ms = now;
    else if (alone) alone = now - g_device_alone_ms < Gate::kSoftReleaseMs;
    g_device_alone.store(alone, std::memory_order_relaxed);
  }
  if (f.cutscene != g_logged_cutscene) {
    g_logged_cutscene = f.cutscene;
    MC_INFO("[mouselook] cutscene signal {} (driving={}, menu={}, map={}, phone={})",
            f.cutscene ? "ON" : "OFF", int(f.driving), int(f.menu), int(f.map), int(f.phone));
  }
  const bool want = g_gate.Step(f, now);
  if (g_gate.why() != g_logged_why) {
    g_logged_why = g_gate.why();
    if (g_mode_lines < kMaxModeLines) {
      ++g_mode_lines;
      MC_INFO("[mouselook] gate reason: {} (mode {})", WhyText(g_logged_why), want ? "ON" : "OFF");
    }
  }
  const bool drag = want && g_gate.why() == Why::Drag;
  g_drag_on.store(drag, std::memory_order_relaxed);
  const bool virtual_look = virtual_focus && want && g_gate.why() == Why::On && !debug_cam;
  g_virtual_look.store(virtual_look, std::memory_order_relaxed);
  if (virtual_look && (capture_dx != 0.0f || capture_dy != 0.0f)) g_virtual_look_motion.Add(capture_dx, capture_dy);
  else if (!virtual_look) g_virtual_look_motion.Clear();
  {
    const float dt = g_drag_last_ms ? float(now - g_drag_last_ms) / 1000.0f : 0.0f;
    g_drag_last_ms = now;
    float dx = 0.0f, dy = 0.0f;
    const bool live = drag && (virtual_focus || Engaged());
    if (live) {
      if (virtual_focus) {
        dx = capture_dx;
        dy = capture_dy;
      } else {
        const rex::PointerDelta motion = input->TakeMotion();
        dx = motion.dx;
        dy = motion.dy;
      }
    }
    if (dx != 0.0f || dy != 0.0f) g_turn_motion.Add(dx, dy);
    StepDrag(g_drag_stick, live, dx, dy, dt, DragParams{});
    const int16_t rx = SteerToAxis(g_drag_stick.x), ry = SteerToAxis(g_drag_stick.y);
    g_drag_axes.store(int32_t(uint32_t(uint16_t(rx)) | (uint32_t(uint16_t(ry)) << 16)), std::memory_order_relaxed);
  }

  if (want != g_logged_want) {
    g_logged_want = want;
    if (g_mode_lines < kMaxModeLines) {
      ++g_mode_lines;
      MC_INFO("[mouselook] relative mouse mode {}: {}", want ? "ON" : "OFF", WhyText(g_gate.why()));
    }
  }

  // Ask for what differs from what was asked: the pointer arbiter (sdk_access.h) gives the input system the strongest
  // wish of the features, which applies it on the UI thread.
  const bool lock_pointer = want && !virtual_focus;
  if (lock_pointer != g_locked.load(std::memory_order_relaxed)) {
    g_locked.store(lock_pointer, std::memory_order_relaxed);
    (void)input->TakeMotion();  // nothing from before counts: the first events of a new grab are not the player's motion
    larecomp::pointer::Want(larecomp::pointer::Owner::kMouseLook, lock_pointer ? rex::PointerMode::kLocked : rex::PointerMode::kFree);
  }
}

bool KeepsViewWhenParked() { return g_keep_view.load(std::memory_order_relaxed); }

bool DeviceAloneIsAway() { return g_device_alone.load(std::memory_order_relaxed); }

bool Take(Client client, float& dx, float& dy) {
  dx = 0.0f;
  dy = 0.0f;
  if (g_virtual_look.load(std::memory_order_relaxed) && Owner(NowMs()) == client) {
    g_virtual_look_motion.Take(dx, dy);
    return true;
  }
  rex::hid::IInputSystem* input = larecomp::sdk::Input();
  if (!input || !Engaged()) return false;
  if (g_drag_on.load(std::memory_order_relaxed)) return false;  // a menu drag owns the motion
  if (Owner(NowMs()) != client) return false;
  const rex::PointerDelta motion = input->TakeMotion();
  dx = motion.dx;
  dy = motion.dy;
  return true;
}

// Relative mouse mode is on: asked for, and the input system applies it (it does not while the window is behind or the
// input is not captured: GetPointerModeToApply).
// CHECK: GetPointerModeToApply is kLocked only while the window is in front and the input captured (IInputSystem::IsActive), so a focus
// loss ends the lock here without a listener; the first events after a grab (TakeMotion is drained at the change) carry no leftover.
bool Engaged() {
  if (!g_locked.load(std::memory_order_relaxed)) return false;
  rex::hid::IInputSystem* input = larecomp::sdk::Input();
  return input && input->GetPointerModeToApply() == rex::PointerMode::kLocked;
}

void TakeDragTurn(float dt, float& dx, float& dy) {
  const int64_t now = NowMs();
  const bool owned = now - g_turn_taken_ms.exchange(now, std::memory_order_relaxed) <= kTurnClaimMs;
  float in_x = 0.0f, in_y = 0.0f;
  g_turn_motion.Take(in_x, in_y);
  if (!owned) {
    g_turn = DragTurn{};
    in_x = in_y = 0.0f;
  }
  StepDragTurn(g_turn, in_x, in_y, dt, dx, dy);
}

bool MenuDragAxes(int16_t& rx, int16_t& ry) {
  if (NowMs() - g_turn_taken_ms.load(std::memory_order_relaxed) <= kTurnClaimMs) {
    rx = ry = 0;
    return false;
  }
  const uint32_t v = uint32_t(g_drag_axes.load(std::memory_order_relaxed));
  rx = int16_t(uint16_t(v & 0xFFFF));
  ry = int16_t(uint16_t(v >> 16));
  return v != 0;
}

}  // namespace larecomp::mouselook

#else  // REXGLUE_HAS_XEO3_TARGET

namespace larecomp::mouselook {

void Want(Client) {}
void Tick() {}
bool Take(Client, float& dx, float& dy) {
  dx = 0.0f;
  dy = 0.0f;
  return false;
}
bool Engaged() { return false; }
bool KeepsViewWhenParked() { return false; }
bool DeviceAloneIsAway() { return false; }
void NoteLookWake() {}
bool LookWakeFresh() { return false; }
void TakeDragTurn(float, float& dx, float& dy) { dx = dy = 0.0f; }
bool MenuDragAxes(int16_t& rx, int16_t& ry) {
  rx = ry = 0;
  return false;
}

}  // namespace larecomp::mouselook

#endif  // REXGLUE_HAS_XEO3_TARGET
