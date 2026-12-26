#pragma once
//
// Force feedback for the steering wheel: the game's effects in, one force out.
//
// The game drives a wheel the way the Xbox 360 had it: a handful of long-running effects
// (spring, constant, damper, square) that it creates once, starts and stops, and rewrites
// dozens of times a second. Wheels on a PC differ in which of those they can play, how many at
// once, and whether rewriting one restarts it. So this does not forward them: it keeps a mirror
// of the game's effects, adds them up in software (spring and damper from the wheel's own
// position and speed) and plays the sum as a single constant force, which every force-feedback
// wheel has. See, sections 6-9 and 16.
//
// Threads: the guest's FFB thread posts commands (Post*, any thread, never blocks); the wheel
// thread owns the wheel and calls everything else. Nothing else touches the force-feedback device.
// The device is DirectInput, not SDL: the SDK's SDL3 is built without haptic support.
//

#include "wheel_ffb_core.h"
#include "wheel_ffb_mix.h"

#include <chrono>
#include <cstdint>

namespace larecomp::wheel::ffb {

using Clock = std::chrono::steady_clock;

// Once, when the game starts and its settings are read. The emergency stop holds for the running game only: saved on,
// it is switched off here. Force feedback switched off or at strength 0 stays so, and the log says it.
void GameStarted();

// Guest side. A command carries the generation it was posted in; anything older than the
// engine's current generation is dropped, so nothing queued before a stop can restart a force.
void PostEffect(bool update, const int32_t* words);
void PostOperation(int32_t id, bool start);
void PostReset();  // DeviceControl: drop every effect
// The game has just worked out the pull against a driven car's tyres, -100..100. `at` is for tests.
void NoteCarDriven(int pull, Clock::time_point at = Clock::now());

#ifdef WHEEL_TEST_KEEPS_LOG
void TestCheckDirection(bool on);  // a made-up (log only) wheel checks its direction as a real one does
int TestOutput();                  // the constant force last worked out, -10000..10000; 0 after a stop
#endif

// What became of force feedback the last time the device was open. Any thread.
Report LastReport();

// Wheel thread.
void NoteReleased();  // the handle is being closed because it was stopping the wheel's input
// `steering_path`: where the wheel's steering is read from, the system's path for it; may be null.
void DeviceOpened(bool virtual_device, uint16_t vid, uint16_t pid, const char* steering_path = nullptr);
void DeviceClosing();  // stops, destroys and closes the force-feedback device

// Any thread, when the process ends (larecomp_app.cpp, the close work): asks the wheel thread to stop every force and release the device
// (DeviceClosing), and waits for it at most `max_ms`. The device is the wheel thread's alone, so the stop is done there: no call from here can race a
// force that thread starts. It never blocks longer than `max_ms` and takes no lock: a wheel thread that is stuck in a device call is left alone
// (false), and the process ends without the stop, as it did before. True at once when no real device is open (none, log only, already closed).
// From the call on, no device is opened any more and nothing the game queued plays.
bool StopForExit(int max_ms);

struct TickIn {
    Clock::time_point now;
    float pos;          // wheel position, -1..1 over the game's lock-to-lock range
    float pos_raw;      // the same over the wheel's own range (for the sign check)
    bool focused;       // the game window has focus
    bool driving;       // the wheel (not the gamepad) is driving
    uint64_t frame;     // the guest's input frame counter (its heartbeat)
    float speed_ms;     // the car's speed (the HUD hook); 0 when unknown
    bool reading = true;      // the wheel reads something: all exact zeros is a wheel nobody is hearing
    bool car_moving = false;  // a car is being driven and is not standing: no nudge
};
void Tick(const TickIn& in);

}  // namespace larecomp::wheel::ffb
