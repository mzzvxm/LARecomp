#pragma once
// LARecomp settings declared through REX_SETTING.
// All setting owners share the scope "larecomp". Members retain
// the names players know, so `larecomp.<name>` is the full name and `<name>` stays an alias (RegisterAll).

#include <string>

#include <rex/setting.h>
#include <rex/types.h>
#include "settings/immortal.h"

namespace larecomp::settings {

class WheelSettings final : public rex::SettingOwner {
 public:
  WheelSettings() : SettingOwner("larecomp") {}

  REX_SETTING(bool, wheel_auto_setup, true, "The first time a wheel is found that has no section in wheel_profiles.ini, ask whether to run the setup "
    "now (in the setup window). 'Don't ask again' writes a marker so it is not asked "
    "again; the setup can always be started with wheel_learn. Off: never ask.", rex::kDebugOnly);

  REX_SETTING(f64, wheel_cancel_game_deadzone, 0.05, "The game takes a dead zone off what it reads from its sticks and pedals, written for a thumb on a pad. A wheel is precise, so the wheel's output is lifted over it. This value is the steering's, where the game takes one (not on its wheel path); the pedals use the game's own value, read from the game, and keep 2.5% of rest play. 0 gives nothing back.", rex::kDebugOnly);

  REX_SETTING(std::string, wheel_device, "auto", "Which joystick is the wheel. auto: the first one SDL calls a wheel or a known wheel model. off: "
    "none. Anything else is matched against the device name (part of it, any case) or written as "
    "vendor:product in hex (046d:c24f) and opens that device even if SDL does not call it a wheel. "
    "Takes effect when the device is next scanned (about a second).", rex::kDebugOnly);

  REX_SETTING(i32, wheel_device_range, 900, "The lock-to-lock rotation the wheel is set to in its own driver, in degrees. The wheel reports "
    "-1..1 over that range; this and wheel_game_range turn it into the game's range.");

  REX_SETTING(std::string, wheel_fake, "off", "Present the game with a steering wheel without owning one. off: nothing changes. pad: the "
    "real pad or keyboard-and-mouse state is shown as a wheel (stick X steers, triggers are the "
    "pedals, bumpers shift). keys: A/D steer, W throttle, S brake, Q/E shift down/up. Takes "
    "effect on the next input poll.", rex::Allowed("off", "pad", "keys"), rex::kDebugOnly);

  REX_SETTING(bool, wheel_ffb, true, "Force feedback on the steering wheel. Off: the wheel is never given a force.");

  REX_SETTING(bool, wheel_ffb_autocenter, true, "Only used when wheel_ffb_centering is 0: leave the wheel driver's own centring spring on. With centring "
    "above 0 the driver's spring is switched off (two springs would fight). Takes effect when the wheel is "
    "opened.", rex::kDebugOnly);

  REX_SETTING(i32, wheel_ffb_boost, 100, "Makes the forces the game sends to the wheel stronger (the pull in corners, hits, its centring "
    "and damping), 100-500 %, before wheel_ffb_strength limits them. 100 is the game's own level. If the wheel feels "
    "too weak, go up a step at a time: a direct drive wheel gets strong quickly. The road buzz stays gentle at any "
    "value, and the centring added by wheel_ffb_centering is not multiplied.");

  REX_SETTING(i32, wheel_ffb_centering, 40, "Centring added by this program while the game is not running its own spring, "
    "0-100: the most force the centring spring can reach, before wheel_ffb_strength. It is "
    "about a third of that when parked and grows with the car's speed, like the self-aligning force of a real "
    "car, so the wheel returns to centre when let go. It is a native DirectInput spring (the wheel's firmware "
    "does the work) when the wheel allows one. 0 leaves the wheel slack between the game's effects.");

  REX_SETTING(bool, wheel_ffb_log, false, "Log every force-feedback command the game sends while wheel_fake is on: effect id, type, "
    "duration and parameters. Capped so a long race cannot fill the log.", rex::kDebugOnly);

  REX_SETTING(bool, wheel_ffb_panic, false, "Emergency stop for the wheel's force feedback: switching it on stops all force until the game is started "
    "again (or until wheel_ffb_rearm is switched on, with this off). It is not kept: every start begins with it off. "
    "To play without force feedback, switch wheel_ffb off.");

  REX_SETTING(bool, wheel_ffb_rearm, false, "Switch on to arm force feedback again after an emergency stop, or to check the wheel's direction again when it could not be told. "
    "Switch it off again before the next time.");

  REX_SETTING(bool, wheel_ffb_selftest, false, "When force feedback arms, play a staged test and log it: 0.5 s push one way, 0.5 s the other, 2 s of "
    "centring spring (turn the wheel a little and let go), 1 s of damper. Every device call's result and the "
    "wheel's position (every 50 ms) go to the log, so a dead force path shows in the log whatever you feel. "
    "Needs the wheel to be free.", rex::kDebugOnly);

  REX_SETTING(std::string, wheel_ffb_sign, "auto", "Which way a positive constant force turns the wheel (centring does not use it). auto: measured once per "
    "device with short pushes both ways, with the car standing still and your hands off the wheel, and inverted, the usual direction, when it can't tell; normal / inverted: skip the test. If the game's "
    "constant forces push into the turn instead of against it, set the other one.", rex::Allowed("auto", "normal", "inverted"));

  REX_SETTING(std::string, wheel_ffb_spring, "auto", "Who makes the wheel's centering and damping. auto: the wheel's own spring, unless a test push shows the wheel does not "
    "answer it; native: always the wheel's own; own: the game makes them and sends them as constant force, which needs the "
    "force direction to be known.", rex::Allowed("auto", "native", "own"));

  REX_SETTING(i32, wheel_ffb_strength, 70, "Force feedback strength, 0-100: how much of the wheel's full force the game may use. With a "
    "strong wheel, such as a direct drive one, start low and raise it until it feels right. 0 turns the forces off.");

  REX_SETTING(bool, wheel_ffb_trace, false, "Log the force sent to the wheel about four times a second, every device call's result, and every state "
    "change.", rex::kDebugOnly);

  REX_SETTING(i32, wheel_ffb_watchdog_ms, 500, "Force goes to zero when the game has not run an input frame for this long (a loading screen, "
    "a hang) and comes back by itself when it does.", rex::kDebugOnly);

  REX_SETTING(i32, wheel_game_range, 540, "The lock-to-lock rotation that reaches full steering lock in the game, in degrees. The game "
    "reads steering as 8 bits (255 steps), so a smaller range steers finer: 270 deg = 1.06 deg per "
    "step, 540 = 2.1, 900 = 3.5. Full lock is reached before the wheel's own end stop when this is "
    "smaller than wheel_device_range.");

  REX_SETTING(bool, wheel_learn, false, "Open the steering wheel setup window. Switches itself off once the window is open. The pause "
    "menu's CONTROLLER page has the same as STEERING WHEEL SETUP.", rex::kDebugOnly);

  REX_SETTING(std::string, wheel_mode, "auto", "Who drives when a wheel is connected. auto: the wheel until the gamepad is moved, the gamepad "
    "until the wheel is. wheel: always the wheel. gamepad: the wheel is ignored and the game sees "
    "the pad. Only the driving controls switch; Start, Back, A, B and the D-pad work from both.", rex::Allowed("auto", "wheel", "gamepad"));

  REX_SETTING(bool, wheel_pedal_autorange, true, "Pedals that never reach the end of their travel read full once they have been pressed to where "
    "they do reach (after the first firm press). Off: the pedals use their full nominal range. A "
    "pedal with throttle_full / brake_full in the profile is never auto-ranged.", rex::kDebugOnly);

  REX_SETTING(f64, wheel_steer_deadzone, 0.01, "Fraction of the wheel's range around centre that reads as straight ahead (0.01 = 1%).");

  REX_SETTING(f64, wheel_steer_gamma, 1.0, "Shapes steering after the range scaling: 1 is linear, above 1 softens the centre. The game "
    "applies its own curve afterwards, so leave this at 1 unless the car feels twitchy.", rex::kDebugOnly);

  REX_SETTING(bool, wheel_trace, false, "Log, once a second, every axis and pressed button SDL reads from the wheel and what the game is given "
    "(who drives, steering, pedals, buttons). For finding out why a wheel behaves oddly: start the game with it, "
    "reproduce the problem, send the log.", rex::kDebugOnly);

  REX_SETTING(bool, wheel_set_center, false, "Sets the steering center again: hold the wheel straight and turn this on. It writes "
    "where the wheel is now as steer_center in its section of wheel_profiles.ini, leaves everything else there "
    "as it is, and switches itself off.", rex::kDebugOnly);

  REX_SETTING(std::string, wheel_setup_page, "", "Development: open the wheel setup window on this page, without the steps "
    "before it, for pictures: ask, nowheel, start, centre, left, right, rotation, throttle, brake, clutch, "
    "button, gear, done, test.", rex::kDebugOnly);

  REX_SETTING(std::string, wheel_virtual, "off", "Test aid: create a virtual SDL wheel (type wheel, 4 axes, 20 buttons, a hat) driven from the "
    "keyboard (A/D steer, W throttle, S brake, Q/E paddles) so the whole SDL path can be run without "
    "hardware. off, low (pedals rest at -32768) or high (pedals rest at +32767).", rex::Allowed("off", "low", "high"), rex::kDebugOnly);

};

inline larecomp::StaticImmortal<WheelSettings> g_wheel_storage;
inline constexpr WheelSettings& g_wheel = g_wheel_storage.value;

constinit inline auto& wheel_auto_setup = g_wheel.wheel_auto_setup;
constinit inline auto& wheel_cancel_game_deadzone = g_wheel.wheel_cancel_game_deadzone;
constinit inline auto& wheel_device = g_wheel.wheel_device;
constinit inline auto& wheel_device_range = g_wheel.wheel_device_range;
constinit inline auto& wheel_fake = g_wheel.wheel_fake;
constinit inline auto& wheel_ffb = g_wheel.wheel_ffb;
constinit inline auto& wheel_ffb_autocenter = g_wheel.wheel_ffb_autocenter;
constinit inline auto& wheel_ffb_boost = g_wheel.wheel_ffb_boost;
constinit inline auto& wheel_ffb_centering = g_wheel.wheel_ffb_centering;
constinit inline auto& wheel_ffb_log = g_wheel.wheel_ffb_log;
constinit inline auto& wheel_ffb_panic = g_wheel.wheel_ffb_panic;
constinit inline auto& wheel_ffb_rearm = g_wheel.wheel_ffb_rearm;
constinit inline auto& wheel_ffb_selftest = g_wheel.wheel_ffb_selftest;
constinit inline auto& wheel_ffb_sign = g_wheel.wheel_ffb_sign;
constinit inline auto& wheel_ffb_spring = g_wheel.wheel_ffb_spring;
constinit inline auto& wheel_ffb_strength = g_wheel.wheel_ffb_strength;
constinit inline auto& wheel_ffb_trace = g_wheel.wheel_ffb_trace;
constinit inline auto& wheel_ffb_watchdog_ms = g_wheel.wheel_ffb_watchdog_ms;
constinit inline auto& wheel_game_range = g_wheel.wheel_game_range;
constinit inline auto& wheel_learn = g_wheel.wheel_learn;
constinit inline auto& wheel_mode = g_wheel.wheel_mode;
constinit inline auto& wheel_pedal_autorange = g_wheel.wheel_pedal_autorange;
constinit inline auto& wheel_steer_deadzone = g_wheel.wheel_steer_deadzone;
constinit inline auto& wheel_steer_gamma = g_wheel.wheel_steer_gamma;
constinit inline auto& wheel_trace = g_wheel.wheel_trace;
constinit inline auto& wheel_set_center = g_wheel.wheel_set_center;
constinit inline auto& wheel_setup_page = g_wheel.wheel_setup_page;
constinit inline auto& wheel_virtual = g_wheel.wheel_virtual;

}  // namespace larecomp::settings
