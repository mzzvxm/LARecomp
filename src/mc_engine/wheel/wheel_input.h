#pragma once
//
// The host side of the steering wheel: finds a wheel through SDL3's joystick API,
// turns its raw axes and buttons into what the Xbox 360 racing wheel would report,
// and decides, per poll, whether the wheel or the gamepad is driving.
// wheel_fake.cpp owns the guest hooks and calls in here. See
// (sections 6, 10 and 14).
//

#include <cstdint>

namespace larecomp::wheel {

// The slice of X_INPUT_GAMEPAD the wheel can change, in host order.
struct PadIn {
    uint16_t buttons = 0;
    uint8_t lt = 0;
    uint8_t rt = 0;
    int16_t lx = 0;
    int16_t ly = 0;
    int16_t rx = 0;
    int16_t ry = 0;
    bool game_reads_wheel = false;  // the game reads steering through its wheel path, with no dead zone
    float pedal_zone = 0.2f;        // the dead zone the game takes off a pedal, as it holds it now
};

// Hooks up the wheel settings and starts the wheel thread. Called once at the start of
// the app.
void EarlyInit();

// True while a wheel is connected, open and the mode allows it (wheel_mode is not
// "gamepad"). The guest sees a wheel exactly when this is true; it is sampled by
// the capabilities hook every frame, so it is cheap and never blocks.
bool WheelPresent();

// False while the gamepad has taken over from a wheel that is present. Never blocks.
bool WheelDrives();

// True while the triggers the guest reads are the wheel's pedals. Never blocks.
bool PedalsFromWheel();

// How often a wheel has come into use: used for the first time, plugged back in, set up, or allowed again by
// wheel_mode. Never blocks.
uint32_t WheelArrivals();

// Lock-free snapshots for the keyboard steering rate's hot path. Updated by
// the wheel thread and setting callbacks; stale wheel samples expire.
bool SteeringWheelPresent();
bool SteeringFakeWheelOn();

// One input poll. `pad` is what the pad / keyboard-and-mouse underneath reported;
// on return it is what the guest should see. Does nothing and returns false when no
// wheel is present. Called from the guest's input thread.
bool ApplyToState(PadIn& pad, bool manual_transmission);

// What the game says about the car being driven, from the HUD update (midasm hook in
// wheel_fake.cpp, once per frame while the HUD is up). gear: -1 reverse, 0 neutral, 1..N.
// speed_ms is the car's speed, forward_ms the same along the car's own length, below 0 while it backs. The H-shifter
// emulation steers by them.
void NoteHudGear(int gear, float speed_ms, float forward_ms);

// The player's control style shifts by hand (Manual) or not. Every input poll, once the game has built the
// control map; the setup says so when a shifter is moved and the style is Automatic.
void NoteTransmission(bool manual);

// One call per guest input frame (rex_sub_8260C4D0, the game's per-frame input update; the pad is
// polled once inside it). Counts frames so a button press can be made exactly one frame long, and
// doubles as the guest's heartbeat.
void NoteInputFrame();

}  // namespace larecomp::wheel
