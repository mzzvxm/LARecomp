#pragma once
// Motors off without the input system, for the ways out that skip its teardown: the fast exit, a hung close, a crash. A wired Xbox
// pad keeps its last level when the process that set it goes away. Arm() loads XInput while the process is healthy; Now() takes no
// lock and no memory of ours, so a crash report may call it. Linux ends a device's effects with the process.

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <xinput.h>
#include <atomic>
#endif

namespace larecomp::pad_motors {

#if defined(_WIN32)
using SetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);
inline std::atomic<SetStateFn> g_set_state{nullptr};

// Called with the game's first rumble.
inline void Arm() {
  if (g_set_state.load()) return;
  if (HMODULE xinput = LoadLibraryExW(L"xinput1_4.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
    g_set_state.store(reinterpret_cast<SetStateFn>(GetProcAddress(xinput, "XInputSetState")));
  }
}

// Every XInput pad, and nothing when the game never ran a motor.
inline void Now() {
  if (const SetStateFn set_state = g_set_state.load()) {
    for (DWORD slot = 0; slot < XUSER_MAX_COUNT; ++slot) {
      XINPUT_VIBRATION off{};
      set_state(slot, &off);
    }
  }
}
#else
inline void Arm() {}
inline void Now() {}
#endif

}  // namespace larecomp::pad_motors
