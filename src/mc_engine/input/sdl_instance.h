#pragma once
//
// Which SDL does this executable's own SDL code talk to?
//
// The SDK's window, its event pump and its SDL input driver live in the SDK's runtime. On the 0.10 line
// of the SDK on Windows that runtime is rexruntime.dll with SDL3 linked INTO it as a static library, and
// larecomp.exe has a second static SDL3 of its own: two separate SDLs in one process (own hint table,
// own environment snapshot, own device list and event queue). The exe's copy has no window and nothing
// pumps its queue. From 0.11 on, and on Linux, there is one SDL: the exe's calls reach the SDK's.
//
// Every place that used to say "the SDK's input_backend is sdl, so this is the same SDL" must ask
// OneSdl() instead. Where it says no, the exe's SDL code initialises and polls its own copy on purpose
// and never asks about, or pushes events into, a copy that has nobody listening.
//
// Pure functions only (no SDL include), so the rules have a check that needs no game:
// sdl_instance_test.cpp (cmake target larecomp_sdl_instance_test).

#include <cstdint>
#include <string>

namespace larecomp::sdlinst {

// Compile time: do the exe's SDL calls reach the same SDL the SDK uses? CMake defines LARECOMP_SHARED_SDL
// where the SDK ships SDL3 as one shared library (the 0.11 line: SDL3.dll next to the exe). Without it,
// Windows is the two-copies case; the other platforms keep the one-SDL assumption they always had
// (ELF symbol interposition makes the library's SDL calls bind to the exe's SDL).
#if defined(LARECOMP_SHARED_SDL)
inline constexpr bool kExeSdlIsSdks = true;
#elif defined(_WIN32)
inline constexpr bool kExeSdlIsSdks = false;
#else
inline constexpr bool kExeSdlIsSdks = true;
#endif

// True when the SDK's pad driver is SDL AND it is the very SDL the exe calls. (A driver that is not SDL,
// "xinput", leaves the exe's SDL to itself even when the library is shared.)
constexpr bool OneSdl(bool exe_sdl_is_sdks, std::string_view input_backend) {
    return exe_sdl_is_sdks && input_backend == "sdl";
}
constexpr bool OneSdl(std::string_view input_backend) {
    return OneSdl(kExeSdlIsSdks, input_backend);
}

// The wheel thread starts its joystick layer only after the SDK's SDL driver has started the gamepad
// layer. SDL posts GAMEPAD_ADDED for the pads already there when the gamepad layer starts, so the driver
// sees them by itself; the exe posts none of its own (a second one left the driver with a pad that a
// removal could not clear). That wait can only be asked of the SDK's own SDL: with two copies the exe's
// SDL gamepad layer is not the driver's, nothing may wait for it, and it is never started by anyone but a
// dialog (waiting for it kept the wheel layer from ever coming up).
constexpr bool MustWaitForSdkGamepadLayer(bool one_sdl, bool gamepad_layer_up) {
    return one_sdl && !gamepad_layer_up;
}

// SDL_GAMECONTROLLER_IGNORE_DEVICES is the player's own (or Steam's): the game never writes it. SDL
// applies that list when it looks for joysticks, not only for gamepads (SDL_ShouldIgnoreJoystick asks
// SDL_ShouldIgnoreGamepad), so a wheel put there is not found at all. Nothing is needed to keep the SDK's
// gamepad layer off a wheel: SDL has no gamepad mapping for the known models and makes none for them.

}  // namespace larecomp::sdlinst
