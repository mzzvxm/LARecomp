#pragma once
// LARecomp settings declared through REX_SETTING.
// All setting owners share the scope "larecomp". Members retain
// the names players know, so `larecomp.<name>` is the full name and `<name>` stays an alias (RegisterAll).

#include <string>

#include <rex/setting.h>
#include <rex/types.h>
#include "settings/immortal.h"

namespace larecomp::settings {

class DiagnosticsSettings final : public rex::SettingOwner {
 public:
  DiagnosticsSettings() : SettingOwner("larecomp") {}

  REX_SETTING(bool, cam_trace, false, "Write cam_trace.csv: every game update's camera (position, direction, shake), the player "
    "car's position and the clock's time step, every guest swap, and when each frame was "
    "presented and reached the screen. For measuring camera judder.", rex::kDebugOnly);

  REX_SETTING(bool, detailed_logs, false, "Writes more detail to the log file for bug reports. Leave off unless someone asks for it.");

  REX_SETTING(bool, lowcpu_probe, false, "Every 10 s, two lines in the log about a PC with few cores: how late the game's audio callback "
    "and its 1 ms clock tick were (counts of gaps over 8, 12 and 20 ms, clock staleness) and the "
    "CPU time of the audio worker and the timer-queue thread. Only reads. For crackling sound and "
    "stutter when the processor is busy: start the game with it, reproduce the problem, send the "
    "log.", rex::kDebugOnly);

  REX_SETTING(bool, lzx_native_check_all, false, "Run the recompiled LZX decoder next to the native one for every stream, not only the first few, "
    "and compare every call. Slower than either alone: for validating a whole session. Read at start.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mcla_guest_timing, false, "Log mean and p95 elapsed time per frame for game updates, graphics submission and recomp hooks. Live.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_debug_title_restart, 0, "Debug: this many seconds after the title screen's first update, ask the game to restart itself "
    "the way it does for added content, to check that it starts again. 0 = never.", rex::kDebugOnly);

  REX_SETTING(bool, ui_text_pool_repair, true, "A menu or HUD movie whose text blocks have run out is given more, where the game stops with \"string pool is full\". Off = the game's own code. Live.", rex::kDebugOnly);

  REX_SETTING(i32, ui_text_pool_blocks, 0, "Debug: make each menu or HUD movie's text pool this many blocks, to reach its end quickly. 0 = what the game asks for. Read when a movie is loaded.", rex::kDebugOnly, rex::Range{0, 65535});

  REX_SETTING(i32, ui_text_pool_limit, 65535, "Debug: the most text blocks a movie's pool grows to. At the limit a text is shortened or left empty. Live.", rex::kDebugOnly, rex::Range{0, 65535});

  REX_SETTING(i32, ui_text_pool_log_seconds, 60, "Debug: how often the log says how full a movie's pools are, while that changes. Live.", rex::kDebugOnly, rex::Range{1, 3600});

  REX_SETTING(std::string, mcla_hang_close_at, "", "Debug, read when a close starts (the window's close or the pause menu's Quit): the close stops on purpose at the named step and the close watchdog ends the game with status 124, so the thread report it writes can be checked. "
    "The names are the steps of a close in order: renderer_stop, run_ended, stop, title_unload, stop_returned, shutdown_listener, shutdown_builds, shutdown_discord, shutdown_timer, "
    "shutdown_settings, shutdown_log, shutdown_done, release, released, finish_flush, finish_exit. Empty (the default) or any other text = the close runs as usual.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_stall_frame_seconds, 0, "Debug, read once, about 10 s after the first frame: the game's frame stops on purpose for this many seconds, so the frame stall watchdog's thread report (its looks at 6 s and 12 s into a stall) can be checked, and the game then goes on. 0 (the default) = off.", rex::kDebugOnly, rex::Range{0, 600});

  REX_SETTING(i32, mcla_traffic_probe, 0, "Debug, live, never saved: every this many updates log the ambient (traffic) cars one by one (model, position, heading, speed, the rail, "
    "the LOD), the ambient and layout pools (capacity, live count, free slots), the opponent and racer pools and the police patrols, and one "
    "SUMMARY line, all as '[traffic-probe]' lines. It reads the game and changes nothing. 0 = off.", rex::kDebugOnly, rex::Range{0, 36000});

  REX_SETTING(bool, mcla_traffic_step_fix, true, "Debug, live: draw traffic cars where they are at this frame's time, so they move evenly when frames do not. "
    "Off draws them where the game has them.", rex::kDebugOnly);

  REX_SETTING(bool, mcla_traffic_lean_fix, true, "Debug, live: keep a traffic car's drawn body lean steady at high frame rates. "
    "Off draws the game's unsmoothed lean.", rex::kDebugOnly);

  REX_SETTING(f64, mcla_traffic_trace_lift, 0.0, "Debug: draw the traffic cars this many metres up and to one side, to see which parts of a car follow its drawn position.", rex::kDebugOnly, rex::Range{0.0, 10.0});

  REX_SETTING(bool, mcla_traffic_trace, false, "Debug, live, never saved: log one line a frame with where the nearest traffic cars are in the simulation and on screen, "
    "for measuring whether they move evenly.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_traffic_trace_jitter_ms, 0, "Debug: make frames uneven by adding a random wait of up to this many milliseconds to every update.", rex::kDebugOnly, rex::Range{0, 50});

  REX_SETTING(f64, mcla_traffic_probe_ahead, 25.0, "Debug: how far in front of the player's car, in metres, the spawn test places the car.", rex::kDebugOnly, rex::Range{5.0, 100.0});

  REX_SETTING(i32, mcla_traffic_probe_detail, 1, "Debug: how much of each traffic probe sample is logged. 0 = the pools, the census and the SUMMARY line; 1 = and the 20 nearest cars; 2 = "
    "and every car (up to 200). The census always counts all of them.", rex::kDebugOnly, rex::Range{0, 2});

  REX_SETTING(std::string, mcla_traffic_probe_model, "", "Debug: the ambient type (the car's model name in the game's own list, logged by the traffic probe as 'types') the spawn test asks for. "
    "Empty = the first regular car type of the game's list.", rex::kDebugOnly);

  REX_SETTING(i32, mcla_traffic_probe_spawn, 0, "Debug, live, never saved: a set to a number other than 0 (and other than the last one acted on) makes ONE call to the game's "
    "AmbientMgr_AddAmbientToLayout, asking it to place an ambient car of mcla_traffic_probe_model mcla_traffic_probe_ahead metres in front "
    "of the player, and follows what comes of it in the log for two minutes. Free roam only, with a layout slot free, at most three calls "
    "in a run of the game; a refusal is logged with its reason. 0 = off and re-arms (the same number again does nothing).", rex::kDebugOnly, rex::Range{0, 1000000});

  REX_SETTING(bool, photo_ui_trace, false, "Log the UI statechart while the photo album scene is up (photo mode, the album, "
    "the Rate My Ride snapshots): events posted and dispatched, delayed events, the "
    "UI.* and photoAlbum.* commands with the states they touch, and the paced movies' "
    "frame counts every 10 seconds. Silent everywhere else.", rex::kDebugOnly);

  // Diagnostic: dumps every tune field as it registers. Off by default -- it fires for
  // every tune in the game (about 1100 unique names across ~28 classes) -- but it is the
  // only way to see a tune's live layout, so it stays.
  REX_SETTING(bool, tune_field_probe, false, "Log every tune field name as it registers.", rex::kDebugOnly);

  REX_SETTING(i32, race_camera_test, 0, "Testing aid for the race camera watch. 1 = keep the next race start camera after its scene; 2 = treat the picture as a menu camera with the HUD off; 3 = switch the HUD form off 3 s into a race. 0 = off.", rex::kDebugOnly, rex::Range{0, 3});

  REX_SETTING(bool, ui_color_log, false, "Log every distinct Flash UI color (movie, draw site, ARGB, bound texture) "
    "with a running count, to measure the families ui_theme_* recolors.", rex::kDebugOnly);

  REX_SETTING(bool, warp_transition_test_miss, false, "Testing aid: hide the running transition from the warper's own end check, so "
    "every cinematic warp ends the way the stuck ones do -- the transition finishes "
    "and reports it while the warper is not looking. With warp_transition_fix off "
    "this reproduces the stuck garage facade on demand.", rex::kDebugOnly);

  REX_SETTING(int32_t, warp_wait_test, 0, "Testing aid: hold the loading wait before a warp's flight. 0 = off, 1 = the camera's "
    "first move never ends, 2 = the time scale stays at 0.5, 3 = the race script's scene is never ready.",
    rex::kDebugOnly);

  REX_SETTING(bool, warp_transition_trace, false, "Log every frame the warper spends waiting on a cinematic warp transition: the "
    "transition's time, duration, active flag and the frame delta.", rex::kDebugOnly);

  REX_SETTING(bool, mouse_drag_diag, false, "Log, once a second, which of the game's raw right-stick readers ran and what the game's pad records hold "
    "(for the mouse drag in the garage and the menus).", rex::kDebugOnly);

};

inline larecomp::StaticImmortal<DiagnosticsSettings> g_diagnostics_storage;
inline constexpr DiagnosticsSettings& g_diagnostics = g_diagnostics_storage.value;

constinit inline auto& cam_trace = g_diagnostics.cam_trace;
constinit inline auto& detailed_logs = g_diagnostics.detailed_logs;
constinit inline auto& lowcpu_probe = g_diagnostics.lowcpu_probe;
constinit inline auto& lzx_native_check_all = g_diagnostics.lzx_native_check_all;
constinit inline auto& mcla_guest_timing = g_diagnostics.mcla_guest_timing;
constinit inline auto& mcla_debug_title_restart = g_diagnostics.mcla_debug_title_restart;
constinit inline auto& ui_text_pool_repair = g_diagnostics.ui_text_pool_repair;
constinit inline auto& ui_text_pool_blocks = g_diagnostics.ui_text_pool_blocks;
constinit inline auto& ui_text_pool_limit = g_diagnostics.ui_text_pool_limit;
constinit inline auto& ui_text_pool_log_seconds = g_diagnostics.ui_text_pool_log_seconds;
constinit inline auto& mcla_hang_close_at = g_diagnostics.mcla_hang_close_at;
constinit inline auto& mcla_stall_frame_seconds = g_diagnostics.mcla_stall_frame_seconds;
constinit inline auto& mcla_traffic_probe = g_diagnostics.mcla_traffic_probe;
constinit inline auto& mcla_traffic_probe_ahead = g_diagnostics.mcla_traffic_probe_ahead;
constinit inline auto& mcla_traffic_probe_detail = g_diagnostics.mcla_traffic_probe_detail;
constinit inline auto& mcla_traffic_probe_model = g_diagnostics.mcla_traffic_probe_model;
constinit inline auto& mcla_traffic_probe_spawn = g_diagnostics.mcla_traffic_probe_spawn;
constinit inline auto& mcla_traffic_step_fix = g_diagnostics.mcla_traffic_step_fix;
constinit inline auto& mcla_traffic_trace = g_diagnostics.mcla_traffic_trace;
constinit inline auto& mcla_traffic_lean_fix = g_diagnostics.mcla_traffic_lean_fix;
constinit inline auto& mcla_traffic_trace_lift = g_diagnostics.mcla_traffic_trace_lift;
constinit inline auto& mcla_traffic_trace_jitter_ms = g_diagnostics.mcla_traffic_trace_jitter_ms;
constinit inline auto& photo_ui_trace = g_diagnostics.photo_ui_trace;
constinit inline auto& race_camera_test = g_diagnostics.race_camera_test;
constinit inline auto& tune_field_probe = g_diagnostics.tune_field_probe;
constinit inline auto& ui_color_log = g_diagnostics.ui_color_log;
constinit inline auto& warp_transition_test_miss = g_diagnostics.warp_transition_test_miss;
constinit inline auto& warp_transition_trace = g_diagnostics.warp_transition_trace;
constinit inline auto& warp_wait_test = g_diagnostics.warp_wait_test;
constinit inline auto& mouse_drag_diag = g_diagnostics.mouse_drag_diag;

}  // namespace larecomp::settings
