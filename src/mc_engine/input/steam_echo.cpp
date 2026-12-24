// The glue of steam_echo_core.h: SDL's gamepad events tell it what the pads do, the window's key and mouse button
// events are asked about before anything else sees them (ui_events.h SetInputFilter).

#include "steam_echo.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <chrono>
#include <cstdint>

#include "larecomp_log.h"
#include "mc_engine/keyboard_native.h"
#include "mc_engine/menus/keyboard_capture.h"
#include "mc_engine/ui_events.h"
#include "settings/larecomp_settings.h"
#include "steam_echo_core.h"

namespace larecomp::input {
namespace {

SteamEchoGate& Gate() {
  static SteamEchoGate* gate = new SteamEchoGate();  // SDL may call the watch at exit
  return *gate;
}

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

DirectPads& Pads() {
  static DirectPads* pads = new DirectPads();
  return *pads;
}

// The ids in the GUID are the device's own: under Steam Input they are the virtual pad's, whatever SDL_GetGamepadVendor says.
bool DirectValvePad(SDL_JoystickID id) {
  uint16_t vendor = 0, product = 0;
  SDL_GetJoystickGUIDInfo(SDL_GetJoystickGUIDForID(id), &vendor, &product, nullptr, nullptr);
  return IsDirectValvePad(vendor, product);
}

// Buttons a hand presses. MISC3 to MISC6 are a Steam Controller's touch senses (sticks and grips), on all the time it is held.
bool IsPress(int button) { return button >= 0 && (button < SDL_GAMEPAD_BUTTON_MISC3 || button > SDL_GAMEPAD_BUTTON_MISC6); }

// The pads there before the watch was: the lock keeps one from coming or going between the list and the count.
void CountPads() {
  SDL_LockJoysticks();
  int count = 0;
  if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
    for (int i = 0; i < count; ++i) {
      if (DirectValvePad(ids[i])) Pads().Add(ids[i]);
    }
    SDL_free(ids);
  }
  SDL_UnlockJoysticks();
}

void TakeBack(const std::vector<int>& ids) {
  for (const int id : ids) {
    larecomp::keyboard::CancelKey(id);
    larecomp::keyboard_menu::capture_gate().retract(id);
  }
}

// Any thread that pumps or updates SDL's joysticks.
bool SDLCALL OnSdlEvent(void*, SDL_Event* e) {
  switch (e->type) {
    case SDL_EVENT_GAMEPAD_ADDED:
      if (DirectValvePad(e->gdevice.which)) Pads().Add(e->gdevice.which);
      break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
      if (IsPress(e->gbutton.button) && Pads().Has(e->gbutton.which)) {
        TakeBack(Gate().Button(e->gbutton.which, e->gbutton.button, e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, NowMs()));
      }
      break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
      if (Pads().Has(e->gaxis.which)) {
        const bool trigger = e->gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || e->gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
        TakeBack(Gate().Axis(e->gaxis.which, e->gaxis.axis, e->gaxis.value, trigger, NowMs()));
      }
      break;
    case SDL_EVENT_GAMEPAD_REMOVED:
      Pads().Remove(e->gdevice.which);
      Gate().PadGone(e->gdevice.which);
      break;
    default:
      break;
  }
  return true;
}

int MouseId(rex::MouseButton button) {
  switch (button) {
    case rex::MouseButton::kLeft: return 0x01;
    case rex::MouseButton::kRight: return 0x02;
    case rex::MouseButton::kMiddle: return 0x04;
    case rex::MouseButton::kX1: return 0x05;
    case rex::MouseButton::kX2: return 0x06;
    default: return 0;
  }
}

// UI thread, before the binding capture and every listener. True: nobody hears of the event.
bool Filter(rex::InputEvent& e) {
  using Type = rex::InputEvent::Type;
  int id = 0;
  bool down = false;
  switch (e.type) {
    case Type::kKeyDown: id = int(e.key); down = true; break;
    case Type::kKeyUp: id = int(e.key); break;
    case Type::kButtonDown: id = MouseId(e.button); down = true; break;
    case Type::kButtonUp: id = MouseId(e.button); break;
    default: return false;
  }
  if (id <= 0) return false;
  if (!down) return Gate().KeyUp(id);  // also with the switch off: a swallowed press keeps its release swallowed
  // Without a Valve pad nothing of SDL's is touched.
  if (!Pads().Any() || !larecomp::settings::input_steam_echo_filter.Get()) return Gate().KeyDown(id, e.repeat, NowMs(), false);
  // The pad's report is out before Steam can have made a key of it: read it before judging the key.
  SDL_UpdateJoysticks();
  return Gate().KeyDown(id, e.repeat, NowMs());
}

}  // namespace

void StartSteamEchoFilter() {
  static std::atomic<bool> started{false};
  if (started.load(std::memory_order_acquire) || !SDL_WasInit(SDL_INIT_GAMEPAD) || started.exchange(true)) return;
  if (!SDL_AddEventWatch(OnSdlEvent, nullptr)) {
    LARECOMP_APP_WARN("[input] SDL would not add the event watch for the Steam Controller's echoes: {}", SDL_GetError());
    return;
  }
  CountPads();
  larecomp::uievents::SetInputFilter(&Filter);
}

}  // namespace larecomp::input
