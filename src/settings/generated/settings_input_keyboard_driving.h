#pragma once
// LARecomp settings declared through REX_SETTING.
// All setting owners share the scope "larecomp". Members retain
// the names players know, so `larecomp.<name>` is the full name and `<name>` stays an alias (RegisterAll).

#include <string>

#include <rex/setting.h>
#include <rex/types.h>
#include "settings/immortal.h"

namespace larecomp::settings {

class InputKeyboardDrivingSettings final : public rex::SettingOwner {
 public:
  InputKeyboardDrivingSettings() : SettingOwner("larecomp") {}

  REX_SETTING(std::string, kb_drive_brake, "S,Down", "Driving: brake / reverse");

  REX_SETTING(std::string, kb_drive_camera, "V", "Driving: change camera, one step along the game's cycle (the pad's RB)");

  REX_SETTING(std::string, kb_drive_camera_keys, "1,2,3,4,5", "Driving: keys that jump straight to a camera, slot 1..5 (empty = off). The game only "
    "has a button that steps through its cameras; the jump presses it for you, as many "
    "times as the cycle needs, and stops on the one asked for.");

  REX_SETTING(std::string, kb_drive_camera_views, "4,0,3,2,1", "Driving: which camera each slot above selects, as the game numbers them: 0 bumper, "
    "1 cockpit, 2/3/4 the chase views. Default: slot 1 action(4), 2 bumper(0), 3 classic(3), "
    "4 static(2), 5 cockpit(1). Swap numbers here if 3 and 4 turn out the other way round.");

  REX_SETTING(std::string, kb_drive_camera_1_keys, "1", "Driving: camera 1 keys");
  REX_SETTING(std::string, kb_drive_camera_2_keys, "2", "Driving: camera 2 keys");
  REX_SETTING(std::string, kb_drive_camera_3_keys, "3", "Driving: camera 3 keys");
  REX_SETTING(std::string, kb_drive_camera_4_keys, "4", "Driving: camera 4 keys");
  REX_SETTING(std::string, kb_drive_camera_5_keys, "5", "Driving: camera 5 keys");
  REX_SETTING(std::string, kb_drive_camera_1_view, "4", "Driving: camera 1 view");
  REX_SETTING(std::string, kb_drive_camera_2_view, "0", "Driving: camera 2 view");
  REX_SETTING(std::string, kb_drive_camera_3_view, "3", "Driving: camera 3 view");
  REX_SETTING(std::string, kb_drive_camera_4_view, "2", "Driving: camera 4 view");
  REX_SETTING(std::string, kb_drive_camera_5_view, "1", "Driving: camera 5 view");
  REX_SETTING(bool, kb_drive_camera_migrated, false, "Camera key lists have been migrated from the older settings", rex::kDebugOnly);

  REX_SETTING(std::string, kb_drive_gas, "W,Up", "Driving: accelerate");

  REX_SETTING(std::string, kb_drive_handbrake, "Space", "Driving: handbrake (the pad's A)");

  REX_SETTING(std::string, kb_drive_headlights, "H", "Driving: headlights (the pad's Y)");

  REX_SETTING(std::string, kb_drive_horn, "G", "Driving: horn");

  REX_SETTING(std::string, kb_drive_lookback, "R,RMB", "Driving: look back. RMB is the right mouse button.");

  REX_SETTING(std::string, kb_drive_map, "M", "Driving: map");

  // "Shift,X,LMB": X stays on nitro as well as Shift (a pad habit). It used to be needed so that the prompt for the pad's X, painted with the menu's X key, did what the pad's X
  // does on the road (KBM-DESIGN 1.3 item 8); the prompts now show the driving key on the road (prompt_glyphs.h, Context), so the first key with a cap, Shift, is what shows there.
  REX_SETTING(std::string, kb_drive_nitro, "Shift,X,LMB", "Driving: nitro (the pad's X). On the road the X prompt shows the first of these keys that has a cap. LMB is the left mouse button.");

  REX_SETTING(std::string, kb_drive_music_next, "Period", "Driving: next song on the radio (the pad's D-pad right)");

  REX_SETTING(std::string, kb_drive_music_pause, "P", "Driving: turn the music off, or back on");


  REX_SETTING(std::string, kb_drive_popup_back, "", "Driving: answer a pop-up with B (empty = pad only)");

  REX_SETTING(std::string, kb_drive_popup_select, "", "Driving: answer a pop-up with A (empty = pad only; Enter would also be Pause)");

  REX_SETTING(std::string, kb_drive_shift_down, "Q", "Driving: gear down (manual transmission)");

  REX_SETTING(std::string, kb_drive_shift_up, "E", "Driving: gear up (manual transmission)");

  REX_SETTING(std::string, kb_drive_special, "F", "Driving: special ability (the pad's LB).");

  // ── Driving (the player's control-map mapper).
  REX_SETTING(std::string, kb_drive_steer_left, "A,Left", "Driving: steer left (pairs with the right key at the same position)");

  REX_SETTING(std::string, kb_drive_steer_right, "D,Right", "Driving: steer right");

  REX_SETTING(std::string, kb_drive_talk, "T", "Driving: talk");

  // The defaults of the road: WASD and the arrows steer, accelerate and brake; Space is the handbrake; Ctrl is the weight transfer (Caps Lock was a
  // lock key that toggles the host's state); Shift, X or the left mouse button is nitro; the right mouse button looks back (the mouse itself looks around: mouse_look.h). None of
  // these is also a menu key that matters on the road: the menu's keys (kb_ui_*) live in the UI mapper, which the road's mapper never sees, and Start (Enter, Esc) is live only while
  // no menu is open. Q and E are the gears here and the tabs (LB, RB) in a menu; Tab is the map's and the GPS's Back button, never a driving key.
  REX_SETTING(std::string, kb_drive_weight, "Control", "Driving: weight transfer, the 'turn in' of the pad's B (either Ctrl key)");

  REX_SETTING(bool, kb_steer_log, false, "Log the steering ramp: one line per input poll while a steering key is held or the wheel is coming back (at most 3000 lines).", rex::kDebugOnly);
  REX_SETTING(bool, kb_air_lean, true, "Weight transfer with the throttle or brake key leans the car in the air. Off = the keys never move the left stick up or down.", rex::kDebugOnly);
  REX_SETTING(bool, kb_radio_log, false, "Log the radio: its station, song and state each time one of them changes.", rex::kDebugOnly);

  REX_SETTING(bool, kb_steer_ramp, false, "Debug: quick keyboard steering. On = the keys ramp to full lock and back in kb_steer_rise and kb_steer_return seconds. Off = the keys steer like a stick pushed all the way, at the game's own speed.", rex::kDebugOnly);

  REX_SETTING(f64, kb_steer_return, 0.25, "Keyboard steering: seconds from full lock back to centre when the steering key is let go. Shorter = the car straightens up quicker. Used by quick steering only (kb_steer_ramp).", rex::Range{0.05, 2.0});

  // A steering key asks for full lock and the game's own steering turns the wheels. In quick steering the key instead builds to full lock
  // while it is held and returns to centre when it is let go (mouse_look_core.h StepSteer). Either value maps onto the responsive range of the left stick's X axis (KeySteerScope, XamInputGetState wrapper).
  REX_SETTING(f64, kb_steer_rise, 0.20, "Keyboard steering: seconds from centre to full lock while a steering key is held (a tap is a small correction). Shorter = twitchier; 0 gives full lock immediately. Used by quick steering only (kb_steer_ramp).", rex::Range{0.0, 2.0});

};

inline larecomp::StaticImmortal<InputKeyboardDrivingSettings> g_input_keyboard_driving_storage;
inline constexpr InputKeyboardDrivingSettings& g_input_keyboard_driving = g_input_keyboard_driving_storage.value;

constinit inline auto& kb_drive_brake = g_input_keyboard_driving.kb_drive_brake;
constinit inline auto& kb_drive_camera = g_input_keyboard_driving.kb_drive_camera;
constinit inline auto& kb_drive_camera_1_keys = g_input_keyboard_driving.kb_drive_camera_1_keys;
constinit inline auto& kb_drive_camera_2_keys = g_input_keyboard_driving.kb_drive_camera_2_keys;
constinit inline auto& kb_drive_camera_3_keys = g_input_keyboard_driving.kb_drive_camera_3_keys;
constinit inline auto& kb_drive_camera_4_keys = g_input_keyboard_driving.kb_drive_camera_4_keys;
constinit inline auto& kb_drive_camera_5_keys = g_input_keyboard_driving.kb_drive_camera_5_keys;
constinit inline auto& kb_drive_camera_1_view = g_input_keyboard_driving.kb_drive_camera_1_view;
constinit inline auto& kb_drive_camera_2_view = g_input_keyboard_driving.kb_drive_camera_2_view;
constinit inline auto& kb_drive_camera_3_view = g_input_keyboard_driving.kb_drive_camera_3_view;
constinit inline auto& kb_drive_camera_4_view = g_input_keyboard_driving.kb_drive_camera_4_view;
constinit inline auto& kb_drive_camera_5_view = g_input_keyboard_driving.kb_drive_camera_5_view;
constinit inline auto& kb_drive_camera_migrated = g_input_keyboard_driving.kb_drive_camera_migrated;
constinit inline auto& kb_drive_camera_keys = g_input_keyboard_driving.kb_drive_camera_keys;
constinit inline auto& kb_drive_camera_views = g_input_keyboard_driving.kb_drive_camera_views;
constinit inline auto& kb_drive_gas = g_input_keyboard_driving.kb_drive_gas;
constinit inline auto& kb_drive_handbrake = g_input_keyboard_driving.kb_drive_handbrake;
constinit inline auto& kb_drive_headlights = g_input_keyboard_driving.kb_drive_headlights;
constinit inline auto& kb_drive_horn = g_input_keyboard_driving.kb_drive_horn;
constinit inline auto& kb_drive_lookback = g_input_keyboard_driving.kb_drive_lookback;
constinit inline auto& kb_drive_map = g_input_keyboard_driving.kb_drive_map;
constinit inline auto& kb_drive_music_next = g_input_keyboard_driving.kb_drive_music_next;
constinit inline auto& kb_drive_music_pause = g_input_keyboard_driving.kb_drive_music_pause;
constinit inline auto& kb_drive_nitro = g_input_keyboard_driving.kb_drive_nitro;
constinit inline auto& kb_drive_popup_back = g_input_keyboard_driving.kb_drive_popup_back;
constinit inline auto& kb_drive_popup_select = g_input_keyboard_driving.kb_drive_popup_select;
constinit inline auto& kb_drive_shift_down = g_input_keyboard_driving.kb_drive_shift_down;
constinit inline auto& kb_drive_shift_up = g_input_keyboard_driving.kb_drive_shift_up;
constinit inline auto& kb_drive_special = g_input_keyboard_driving.kb_drive_special;
constinit inline auto& kb_drive_steer_left = g_input_keyboard_driving.kb_drive_steer_left;
constinit inline auto& kb_drive_steer_right = g_input_keyboard_driving.kb_drive_steer_right;
constinit inline auto& kb_drive_talk = g_input_keyboard_driving.kb_drive_talk;
constinit inline auto& kb_drive_weight = g_input_keyboard_driving.kb_drive_weight;
constinit inline auto& kb_steer_log = g_input_keyboard_driving.kb_steer_log;
constinit inline auto& kb_air_lean = g_input_keyboard_driving.kb_air_lean;
constinit inline auto& kb_radio_log = g_input_keyboard_driving.kb_radio_log;
constinit inline auto& kb_steer_ramp = g_input_keyboard_driving.kb_steer_ramp;
constinit inline auto& kb_steer_return = g_input_keyboard_driving.kb_steer_return;
constinit inline auto& kb_steer_rise = g_input_keyboard_driving.kb_steer_rise;

}  // namespace larecomp::settings
