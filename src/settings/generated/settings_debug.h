#pragma once
// LARecomp settings declared through REX_SETTING.
// All setting owners share the scope "larecomp". Members retain
// the names players know, so `larecomp.<name>` is the full name and `<name>` stays an alias (RegisterAll).

#include <string>

#include <rex/setting.h>
#include <rex/types.h>
#include "settings/immortal.h"

namespace larecomp::settings {

class DebugSettings final : public rex::SettingOwner {
 public:
  DebugSettings() : SettingOwner("larecomp") {}

  REX_SETTING(i32, mcla_test_audio_xml, 0, "Debug: simulate short audio XML reads. 0 = off, 1 = once each for PoliceVoices and PoliceScript, 2 = every PoliceScript attempt.", rex::kDebugOnly, rex::Range{0, 2});
  REX_SETTING(bool, mcla_direct_city_archive, true, "Read the city archive from the game drive. Turn off to copy it into memory at startup. Restart to apply.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, lzx_stats, false, "Measure pgStreamer LZX decompression (XMemDecompressStream): per-2s window stats "
    "appended to <exe>/lzx_stats.txt. For diagnosing streaming stutter (South Central).", rex::kDebugOnly);

  REX_SETTING(bool, mcla_gfx_probe, false, "Milestone 0: passive D3D9-Xenon probe. Renders nothing, changes nothing. "
                    "Writes mcla_gfx_probe_*.csv next to the executable.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(i32, mcla_gfx_probe_frames, 900, "Milestone 0: number of guest frames to capture before the probe dumps its "
                     "report and goes idle (0 = never stop).", rex::kDebugOnly, rex::Range{0, 100000});

  REX_SETTING(std::string, mcla_dbg_capture_pass, "", "Title DDS capture. Comma-separated side-view names, "
      "EDRAM labels (pitch samples format@tile), or rt:tile IDs. Use scene for pre-tone-map colour alone. "
      "Empty disables capture. Read at start.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(std::string, mcla_dbg_capture_at, "0,30", "Title DDS capture times in whole seconds after the title is ready. "
      "Separate times with commas. Read at start.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(i32, mcla_test_achievement, 0, "Achievement test: the id (18 to 78) of an achievement to hand to the game as earned, "
    "a few seconds after the player is in the game. It is written to the achievement file like any other; 0 does nothing.",
    rex::kDebugOnly, rex::Range{0, 255});

  REX_SETTING(std::string, mcla_test_crash, "", "Crash test for the crash logger: MODE or MODE:SECONDS (5 seconds by default), a few "
    "seconds after the game has started. segv writes to address 0x10 on a worker thread; guest "
    "reads the guest's null page (the runtime logs 'Unhandled guest access violation' first, as for "
    "a real guest crash); stack runs a worker thread out of stack (it has a signal stack); abort "
    "calls abort(); terminate throws an exception nobody catches; illegal runs an illegal "
    "instruction; fpe divides by zero. The log must hold a '!!! CRASH DETECTED !!!' (or '!!! "
    "ABORT DETECTED !!!') report with a stack trace (the abort modes go on with the runtime's own report), and the game dies with the signal's status. Only works "
    "with the debug menu unlocked. macOS supports segv only. Windows supports segv, names, unloaded, segv-held, invalid-held, abort and abort-guest: abort calls abort() on a worker thread; abort-guest makes the main guest thread call an address no function holds at its next frame, so the report is written on a guest thread and has the guest lines; names counts the translated functions that larecomp.exe.sym names, writes the thread report and then crashes like segv; unloaded "
    "loads and frees a system DLL and starts a thread at an address inside it, as a driver's helper "
    "can when it leaves too early; the report's [loader] lines name the module that was there. "
    "segv-held and invalid-held first keep dbghelp's lock on another thread for good, as a symbol "
    "lookup that never returns does, and then crash: segv-held as segv does, invalid-held by calling the "
    "C library's invalid-parameter handler, which writes the abort report. The report waits for the "
    "lock for 3 seconds, says that dbghelp is busy, and lists the module and offset of each frame dbghelp would have named (a frame in larecomp.exe is named from larecomp.exe.sym when that is open).", rex::kRequiresRestart, rex::kDebugOnly);  // was inside a #if in the .cpp: check

  REX_SETTING(bool, mcla_pin_driver_helper, true, "Keep the graphics driver's helper DLL (the AMD driver's amdihk64.dll) loaded once the game has loaded it, so a thread it starts late cannot begin in code that has been unloaded. On by default; off lets the driver unload it as before, to compare or to rule the pin out. Read at start: put it on the command line (--mcla_pin_driver_helper=false) to cover the game's first graphics probes; a value that only larecomp.toml or the environment gives is read after them, and a helper they loaded stays loaded. The start-up log's [gpu] driver helper line says what happened.", rex::kDebugOnly, rex::kRequiresRestart);

};

inline larecomp::StaticImmortal<DebugSettings> g_debug_storage;
inline constexpr DebugSettings& g_debug = g_debug_storage.value;

constinit inline auto& mcla_test_audio_xml = g_debug.mcla_test_audio_xml;
constinit inline auto& mcla_direct_city_archive = g_debug.mcla_direct_city_archive;
constinit inline auto& lzx_stats = g_debug.lzx_stats;
constinit inline auto& mcla_gfx_probe = g_debug.mcla_gfx_probe;
constinit inline auto& mcla_gfx_probe_frames = g_debug.mcla_gfx_probe_frames;
constinit inline auto& mcla_test_achievement = g_debug.mcla_test_achievement;
constinit inline auto& mcla_dbg_capture_at = g_debug.mcla_dbg_capture_at;
constinit inline auto& mcla_dbg_capture_pass = g_debug.mcla_dbg_capture_pass;
constinit inline auto& mcla_pin_driver_helper = g_debug.mcla_pin_driver_helper;
constinit inline auto& mcla_test_crash = g_debug.mcla_test_crash;

}  // namespace larecomp::settings
