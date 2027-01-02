// LarecompApp on rexglue 0.11. See larecomp_app.h for the hook-by-hook map from the 0.10 ReXApp.
// Not compiled yet: each `CHECK:` is a question only the build or a run can answer.

#include "mc_engine/hooks/archive_read.h"
#include "larecomp_app.h"
#include "title_exit_rules.h"

// The generated image of the game (generated/larecomp_init.cpp). Declared here as that file does instead of including the
// whole generated surface (larecomp_init.h pulls in every recompiled function's declaration).
#include <rex/kernel/recompiled_module.h>
rex::kernel::RecompiledModule& GetRecompiledModule();

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include <rex/app/app.h>
#include <SDL3/SDL_video.h>
#if defined(__linux__)
#include <rex/kernel/runtime_settings.h>
#endif
#include <rex/kernel/title_paths.h>
#include <rex/filesystem/xdbf.h>
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/title_exit.h>
#include <rex/logging/log_category.h>
#include <rex/logging/logger.h>
#include <rex/path_settings.h>
#include <rex/platform/file.h>
#include <rex/platform/process.h>
#include <rex/ui/dialog.h>
#include <rex/xam/achievement_manager.h>
#include <rex/xam/content_manager.h>
#include <rex/xam/title_channel.h>

#include "settings/cli_rules.h"
#include "settings/game_screen.h"
#include "settings/input_defaults.h"
#include "settings/larecomp_settings.h"
#if defined(LARECOMP_MAC_NATIVE_ONLY)
#include "settings/mac_renderer.h"
#endif
#include "settings/runtime_defaults.h"
#include "settings_ui/action.h"
#include "gpu/mirror_setting.h"

#include "achievement_metadata.h"
#include "bootprogress/larecomp_boot_progress.h"
#include "bootprogress/larecomp_city_pack.h"
#include "bootprogress/larecomp_pipeline_build.h"
#include "bootprogress/larecomp_shader_build.h"
#include "cpu_level.h"
#include "crash_handler.h"
#include "driver_module_pin.h"
#include "close_phases.h"
#include "close_watchdog.h"
#include "discord_rpc/discord_rpc.h"
#include "exit_fast.h"
#include "game_marker.h"
#include "hang_report_os.h"
#include "isoinstaller/larecomp_iso_installer.h"
#include "larecomp_log.h"
#include "larecomp_version.h"
#include "mc_engine/cinematic/capture_audio.h"
#include "mc_engine/cinematic/capture_mode.h"
#include "mc_engine/cinematic/freecam_runtime.h"
#include "mc_engine/cinematic/state_log.h"
#include "mc_engine/core/logging.h"
#include "mc_engine/input/adaptive_triggers.h"
#include "mc_engine/music/audio_output.h"
#include "os/file_replace.h"
#include "process_exit.h"
#include "run_id.h"
#include "mc_engine/core/config_save.h"
#include "mc_engine/menus/debug_menu.h"
#include "mc_engine/input/device_watch.h"
#include "mc_engine/core/guest_profiler.h"
#include "mc_engine/display/display_mode.h"
#include "mc_engine/display/window_icon.h"
#include "mc_engine/hooks/hooks.h"
#include "mc_engine/input/impulse_triggers.h"
#include "mc_engine/input/map_mouse.h"
#include "mc_engine/keyboard_native.h"
#include "mc_engine/gameplay/map_warp.h"
#include "mc_engine/modloader/modsbrowser/mod_browser_ui.h"
#include "mc_engine/sdk_access.h"
#include "mc_engine/ui/overlay_support.h"
#include "mc_engine/ui_events.h"
#include "os/thread_qos.h"
#include "mc_engine/modloader/dlc_content.h"
#include "mc_engine/modloader/modloader.h"
#include "mc_engine/modloader/mod_session_active.h"
#include "mc_engine/online/identity/identity_store.h"
#include "mc_engine/hooks/vehicle_rename_ui.h"
#include "mc_engine/online/identity/identity_ui.h"
#include "mc_engine/online/friends/friends_ui.h"
#include "mc_engine/online/name_resolver_game.h"
#include "mc_engine/online/online_toast.h"
#include "mc_engine/ui/wheel_setup.h"
#include "mc_engine/online/relay_info.h"
#include "mc_engine/online/server_alias.h"
#include "mc_engine/online/chat/chat.h"
#include "mc_engine/online/friends/friends.h"
#include "mc_engine/online/vote_kick/vote_kick.h"
#include "mc_engine/online/online_speak_live.h"
#include "mc_engine/online/online_version.h"
#include "mc_engine/online/server_browser/browser_ui.h"
#include "mc_engine/online/server_browser/join_server_core.h"
#include "mc_engine/menus/pause_menu.h"
#include "mc_engine/core/restart.h"
#include "mc_engine/core/save_protect.h"
#include "mc_engine/menus/string_table.h"
#include "mc_engine/core/threading.h"
#include "mc_engine/ui/achievements.h"
#include "mc_engine/ui/controller_toast.h"
#include "mc_engine/ui/mod_file_toast.h"
#include "mc_engine/ui/save_notice.h"
#include "mc_engine/hooks/damaged_file.h"
#include "mc_engine/ui/debug_overlay.h"
#include "mc_engine/ui/director_panel.h"
#include "mc_engine/ui/imgui_theme.h"
#include "mc_engine/ui/settings.h"
#include "mc_engine/display/ultrawide.h"
#include "mc_engine/wheel/wheel_ffb.h"
#include "mc_engine/wheel/wheel_input.h"
#include "native_gfx/nocp/nocp_app.h"
#include "native_gfx/nocp/nocp_driver.h"
#include "os/appimage_env.h"
#include "os/shutdown_signals.h"
#include "os/thread_priority.h"
#include "shaderpack/log.h"
#include "profile/larecomp_profile_picker.h"
#include "profile/larecomp_profile_store.h"
#include "saveporter/larecomp_save_porter.h"
#include "spdlog_console.h"
#include "title_memory.h"
#include "crash_options.h"  // LARECOMP_NO_CRASH_DIALOG: an unattended run
#include "gpu/renderer_retry.h"     // one try of the normal renderer after an update
#include "mc_engine/ui/renderer_notice.h"  // the pop-up on the compatibility renderer
#include "gpu/renderer_fallback.h"  // the hidden way to the XENIA renderer; standard library only, so it is here in every build
#if defined(LARECOMP_HAS_GPU)
#include "gpu/choice_box.h"  // the two-button box that fits its labels (Windows; its code is in the gpu library)
#include "gpu/graphics_support.h"  // a PC with neither Direct3D 12 nor Vulkan
#include "gpu/gfx_preset_apply.h"  // the graphics presets at run time (the table and the rules: gpu/gfx_preset.h)
#include "gpu/gpu.h"
#include "gpu/native_window.h"
#include "gpu/vulkan_start.h"
#if defined(_WIN32)
#include "gpu/vulkan_start_guard.h"
#endif
#endif
#include "mc_engine/display/effect_compare.h"  // developer tool: its contents are there only with LARECOMP_DEV_TOOLS

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dxgi.h>  // DedicatedVideoMemory, to size the texture cache against the real adapter
#endif

extern uint8_t* g_guest_mem;

namespace ls = larecomp::settings;

namespace {

#if defined(LARECOMP_HAS_GPU)
// F2 is also the "no" of a vote to kick, and then it is only that.
void TextureDumpKeyPressed() {
  if (!larecomp::vote_kick::TakesVoteKeys()) mcla::gpu::RequestTextureDump();
}
#endif

constexpr rex::CLIAction kActions[] = {
    REX_CLI_ACTION(build_shader_packs, "Builds the shader packs from the game files and exits (the launcher's setup)."),
    REX_CLI_ACTION(precache_pipelines, "Fills the graphics driver's pipeline cache from the packs and exits."),
    REX_CLI_ACTION(build_city_pack, "Builds the city pack (the city's geometry for ray traced shadows) from the game files and exits (the launcher's setup)."),
    REX_CLI_ACTION(build_city_hit, "Builds the city hit data (the hit file and the texture file beside the city pack, for the ray traced effects that read the city's surfaces) and exits (the launcher's setup)."),
    REX_CLI_ACTION(check_city_hit, "Checks the city hit data (stat only; with check_city_hit_deep every file is read back) and exits: exit code 0 when it is in place and current."),
    // MF
    {larecomp::cli::kProbeMachineAction, "Writes machine.json (or --probe_machine=<file>) without opening a window and exits."},
};

// The window's focus tells thread_qos whether the process is the foreground game (os/thread_qos.h): the process is HighQoS while it has focus and goes back to Windows' own
// rules without it. Runs on the UI thread (uievents::DispatchFocus); the line is empty when thread_qos asked nothing of the OS.
void OnFocusForThreadQos(bool focused) {
  const std::string line = larecomp::os::ApplyQosFocus(focused);
  if (!line.empty()) LARECOMP_APP_INFO("{}", line);
}

// Dedicated VRAM of the adapter the game will run on, in MiB, or 0. Used to size the texture cache (the limits are what
// the cache may hold before it evicts: above the card's VRAM it never evicts and WDDM demotes to system memory).
uint32_t DetectVideoMemoryMB() {
#if defined(_WIN32)
  IDXGIFactory1* factory = nullptr;
  if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory)))) {
    return 0;
  }
  uint64_t best = 0;
  IDXGIAdapter1* adapter = nullptr;
  for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
    DXGI_ADAPTER_DESC1 desc{};
    if (SUCCEEDED(adapter->GetDesc1(&desc)) && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
      best = std::max<uint64_t>(best, desc.DedicatedVideoMemory);
    }
    adapter->Release();
    adapter = nullptr;
  }
  factory->Release();
  return static_cast<uint32_t>(best / (1024ull * 1024ull));
#else
  return 0;
#endif
}

// Whether a file can be created in `dir` (made if missing). Controlled Folder Access lets unknown programs read
// Documents but not write there; only a real write shows it.
bool CanWriteTo(const std::filesystem::path& dir) {
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  if (!std::filesystem::is_directory(dir, ec)) return false;
  // A name of its own: two games that start together probe the same folder, and one that finds the other's file open or just removed must not conclude that the folder
  // cannot be written (os/file_replace.h).
  const std::filesystem::path probe = larecomp::os::UniqueTempPath(dir / ".larecomp_write_test");
  {
    std::ofstream f(probe, std::ios::binary | std::ios::trunc);
    if (!f || !(f << 'x') || !f.flush()) return false;
  }
  std::filesystem::remove(probe, ec);
  return true;
}

// %LOCALAPPDATA%\larecomp: where the identity key already lives, and a place that protection leaves writable.
std::filesystem::path LocalUserFolder() {
#if defined(_WIN32)
  if (const wchar_t* local = _wgetenv(L"LOCALAPPDATA"); local && *local) {
    return std::filesystem::path(local) / L"larecomp";
  }
#endif
  return {};
}

// Linux: where the graphics driver keeps the pipelines it compiled (see the 0.10 comment: Steam gives each program a
// cache folder of its own, so the setup run and the game must be pointed at the same one).
void PinDriverShaderCache(const std::filesystem::path& cache_root) {
#if !defined(_WIN32) && !defined(__APPLE__)
  const auto set = [](const char* name, const char* value) {
    const char* now = std::getenv(name);
    const bool by_steam = std::getenv("SteamGameId") || std::getenv("SteamAppId");
    if (now && *now && !by_steam) return;  // the player's own choice
    setenv(name, value, 1);
  };
  std::error_code ec;
  const std::filesystem::path folder = cache_root / "driver";
  std::filesystem::create_directories(folder, ec);
  if (ec) return;
  const std::string text = folder.string();
  set("MESA_SHADER_CACHE_DIR", text.c_str());
  set("MESA_GLSL_CACHE_DIR", text.c_str());
  set("__GL_SHADER_DISK_CACHE_PATH", text.c_str());
  set("__GL_SHADER_DISK_CACHE_SKIP_CLEANUP", "1");
#else
  (void)cache_root;
#endif
}

// A valid game root has default.xex plus one of the archives: the ISO installer writes the xex first and the archives
// after, so a half-finished install must not be accepted and then fail at boot.
bool IsValidGameRoot(const std::filesystem::path& p) {
  std::error_code ec;
  if (!std::filesystem::exists(p / "default.xex", ec)) return false;
  return std::filesystem::exists(p / "xarchive_cache.rpf", ec) || std::filesystem::exists(p / "xarchive_audio.rpf", ec) ||
         std::filesystem::exists(p / "xarchive_audlo.rpf", ec);
}

// The game files: MCLA_GAME_DATA, the folder the installer remembered, then a walk up from the exe (MCLA_Game_Files/,
// game/, assets/, the folder itself). Empty when nothing is found (the installer wizard then runs).
std::filesystem::path FindGameRoot(const std::filesystem::path& user_root, std::vector<std::string>& notes,
                                  bool& remembered_install_rejected) {
  remembered_install_rejected = false;
  if (const char* env = std::getenv("MCLA_GAME_DATA"); env && *env) {
    std::filesystem::path p(env);
    if (IsValidGameRoot(p)) return p;
    notes.push_back(std::string("MCLA_GAME_DATA is set to '") + env +
                    "' but that folder has no default.xex plus xarchive_*.rpf; ignoring it");
  }
  std::string remembered_warning;
  if (const auto remembered = larecomp::RememberedGameInstall(user_root, remembered_warning);
      !remembered.empty()) {
    const auto utf8 = remembered.u8string();
    const std::string remembered_text(utf8.begin(), utf8.end());
    if (IsValidGameRoot(remembered)) {
      LARECOMP_APP_INFO("Game data: using remembered install directory '{}'", remembered_text);
      return remembered;
    }
    std::error_code ec;
    const bool directory = std::filesystem::is_directory(remembered, ec);
    remembered_warning = "remembered install directory '" + remembered_text + "'";
    if (ec && ec != std::errc::no_such_file_or_directory) {
      remembered_warning += " is inaccessible (" + ec.message() + ")";
    } else if (!directory) {
      remembered_warning += " is missing or is not a directory";
    } else {
      remembered_warning += " does not have readable game files";
    }
  }
  remembered_install_rejected = !remembered_warning.empty();
  if (remembered_install_rejected) notes.push_back(std::move(remembered_warning));
  const auto exe = rex::platform::GetExecutableFolder();
  for (std::filesystem::path dir = exe; !dir.empty() && dir != dir.parent_path(); dir = dir.parent_path()) {
    for (const char* sub : {"MCLA_Game_Files", "game", "assets"}) {
      if (IsValidGameRoot(dir / sub)) return dir / sub;
    }
    if (IsValidGameRoot(dir)) return dir;
  }
  notes.push_back("no game data found from the executable folder (" + exe.string() + ")");
  return {};
}

// The thread that runs the app (main: the constructor, Init, Run, Shutdown and, with them, the SDK's unload of the title). The close watchdog's thread report marks it:
// a close that hangs is a hang of this thread.
std::atomic<uint32_t> g_main_thread_id{0};
void NoteMainThread() { g_main_thread_id.store(larecomp::hangreport::CurrentThreadId(), std::memory_order_release); }

}  // namespace

// -----------------------------------------------------------------------------------------------------------------
LarecompApp::LarecompApp() : TitleApp("larecomp", GetRecompiledModule()) {
  const std::string run_id = larecomp::TakeRunId();
  // Before anything reads the environment (the SDK's app root and its Relaunch, RESTART GAME): the launcher is an AppImage and a
  // game it starts inherits APPIMAGE and its siblings, which would move larecomp.toml and logs/ to ~/.config and make a restart
  // start the launcher (os/appimage_env.h). Linux only; the log line waits until the log is open.
  const std::string dropped_appimage_variables = larecomp::os::DropInheritedAppImageVariables();
  // First of all: the named object that says a game is running (game_marker.h). The launcher checks it instead of
  // listing processes. Before the restart wait on purpose: a restarted game holds it beside the old one, so the
  // launcher never sees a gap.
  larecomp::marker::Create();
  // Wait for the previous game before opening the log, reading settings or touching saves and mods.
  const bool restarted = mcla::WaitForRestartedGame();
  // CHECK (L3): LARecomp's own spdlog console/file sink (spdlog_console.cpp) is the SDK's rex::Logger now
  // (ILogger::AddSink, log.* settings); InitLarecompLogging has to become an AddSink in OnInit.
  InitLarecompLogging();
#if defined(_WIN32) && defined(LARECOMP_HAS_GPU)
  const bool vulkan_layer_guard = mcla::gpu::ApplyVulkanStartEnvironment();
#endif
  if (restarted) {
    MC_INFO("[restart] waited for the previous game to exit");
  }
  LARECOMP_APP_INFO("{}", larecomp::SessionLine(larecomp::kBuildId, run_id));
  LARECOMP_APP_INFO("[cpu] package {}; translated {} ({}); CPU: {}", larecomp::cpu::BuiltLevel(),
                    larecomp::cpu::BuiltTranslatedCpu(), larecomp::cpu::BuiltTranslatedFeatures(),
                    larecomp::cpu::DescribeFeatures());
  if (*larecomp::cpu::BuiltTranslatedFallback()) {
    LARECOMP_APP_INFO("[cpu] translated native target fell back to {}: unguarded feature {}",
                      larecomp::cpu::BuiltLevel(), larecomp::cpu::BuiltTranslatedFallback());
  }
  LARECOMP_APP_INFO("[marker] {}", larecomp::marker::Describe());
#if defined(_WIN32) && defined(LARECOMP_HAS_GPU)
  if (vulkan_layer_guard) {
    LARECOMP_APP_INFO("[gpu] disabled the AMD switchable-graphics Vulkan layer for this process ({} = 1)",
                      mcla::gpu::vulkan_start::kAmdSwitchableEnv);
  }
#endif
  if (!dropped_appimage_variables.empty()) {
    LARECOMP_APP_INFO("[env] the launcher's AppImage variables ({}) are not the game's: removed from its environment",
                      dropped_appimage_variables);
  }
  InstallCrashLogger();
  larecomp::driver_pin::Install();
  NoteMainThread();
}

LarecompApp::~LarecompApp() = default;

// The systems the program needs: TitleApp's (Xenos graphics family, audio, input, UI); none for the batch actions,
// which run before any window, renderer or runtime exists (the 0.10 SetupEnvironment did the same by exiting early).
rex::AppSysRequirements LarecompApp::GetRequirements() const {
  if (batch_ != BatchMode::kNone) {
    rex::log::Flush();
    return {};
  }
  // The SDK opens this run's log file before asking for the systems, and asks before it loads any module. Put the
  // lines written so far on disk first: a graphics driver that ends the process during the start then leaves its log.
  rex::log::Flush();
  if (configured_) {
    EndIfNoGraphics();
    ApplyGraphicsProbeDefaults();
  }
  return TitleApp::GetRequirements();
}

std::span<const rex::CLIAction> LarecompApp::GetActions() const { return kActions; }

rex::Result<void> LarecompApp::OnAction(const rex::CLIActionHit& hit) {
  // main scanned the arguments already (SetBatchMode) so GetRequirements() was right; nothing else to do here.
  // MF: the SDK preserves the optional value on the action.
  if (hit.action.name == larecomp::cli::kProbeMachineAction && hit.option.value) {
    const auto& path = *hit.option.value;
    machine_output_ = std::filesystem::path(std::u8string(path.begin(), path.end()));
  }
  return rex::Ok();
}

// The command line the SDK gets: its actions, its path flags and the positionals. Every other option is a SETTING option and
// stays here for OnConfigure, so that one the SDK would stop the start for (see settings/cli_rules.h) costs a log line instead.
rex::CLIArgList LarecompApp::PrepareCommandLine(const rex::CLIArgList& args) {
  std::vector<larecomp::cli::Option> options;
  options.reserve(args.GetOptions().size());
  for (const rex::CLIOption& option : args.GetOptions()) {
    if (option.name == larecomp::titleexit::kFlagName) restarted_by_game_ = true;
    options.push_back({option.name, option.value});
  }
  std::vector<std::string_view> actions;
  for (const rex::CLIAction& action : kActions) {
    actions.push_back(action.name);
  }
  larecomp::cli::Split split = larecomp::cli::SplitCommandLine(options, args.GetPositionals(), actions);
  cli_options_ = std::move(split.settings);
  cli_notes_ = std::move(split.notes);
  return rex::CLIArgList::Parse(std::span<const std::string>(split.sdk));
}

void LarecompApp::OnModules(std::vector<std::string>& modules) {
  TitleApp::OnModules(modules);
  // apu.driver is "larecomp" (below): nothing would ask for the SDL3 audio module, which the audio driver of
  // mc_engine/audio_output.h wraps. The batch actions load no audio at all.
  if (batch_ == BatchMode::kNone) {
    modules.push_back(mcla::audio::kInnerModuleName);
  }
}

void LarecompApp::OnRegisterModules(std::vector<rex::IModule*>& modules) {
  // The no-command-processor driver, selected by gpu.driver = larecomp (nocp_driver.h).
  modules.push_back(&mcla::native_gfx::nocp::Module());
  // The audio driver that never fails to open, selected by apu.driver = larecomp (audio_output.h).
  modules.push_back(&mcla::audio::Module());
}

// -----------------------------------------------------------------------------------------------------------------
// OnConfigure runs after the modules connect and BEFORE the config file, the environment and the command line apply.
// So everything set here is the TITLE layer: LARecomp's own default, which a value from any of those layers overrides.
// That replaces the 0.10 FlagWasConfigured/NoteStartupCvar bookkeeping.
rex::Result<void> LarecompApp::OnConfigure(rex::SettingsRegistry& settings) {
  // The log categories are added by InitLarecompLogging (spdlog_console.cpp): AppInterfaces::Get<ILogger>() is null in OnConfigure.
  REX_TRY_VOID(ls::RegisterAll(settings));  // the owners and the aliases of the old flat names
  ls::ApplyLegacyEnvironment();             // REX_DEBUG_MENU, REX_MCLA_GPU_AO ... as 0.10 spelled them

  // The game probes the graphics adapters (ApplyStartupDefaults, next) before any setting is applied, so the hidden switch
  // of the driver-helper pin is read from the command line here; OnInit reads the setting itself once every layer is in.
  {
    const std::optional<std::string> typed = larecomp::cli::LastValueOf(cli_options_, "mcla_pin_driver_helper");
    larecomp::driver_pin::SetEnabled(larecomp::driver_pin::WantedByText(typed.value_or(std::string()), typed.has_value()));
  }

  // Defaults first (title layer), then the player's file: the file's migrated values (renderer, resolution_scale,
  // input_backend) are written at the same layer, and the last write wins.
  ApplyStartupDefaults(settings);
  ChooseUserFolder();

  // The player's larecomp.toml, key by key (a refused value costs only its own line: see larecomp_settings.h) and with the
  // values whose meaning changed converted. The command line is not applied yet; main hands over a --config_file it saw.
  const std::filesystem::path config =
      config_file_hint_.empty() ? rex::GetPathSettings().config_file.Get() : config_file_hint_;
  // Before the file is read: a new build takes the compatibility renderer's line out once, and a try that failed puts it back.
  if (batch_ == BatchMode::kNone) {
    TryNormalRendererAfterUpdate(config);
  }
  preset_file_facts_ = ls::ApplyPlayerConfig(settings, config);

  // The setting options of the command line, at the layer the SDK would have used (it parses the rest, which has none of them).
  ApplyCommandLineSettings(settings);
  REX_TRY_VOID(larecomp::mods::LockWithoutMods(settings, larecomp::settings::play_without_mods));
  (void)larecomp::mods::ActiveSession();
  ApplyJoinServerLaunch(settings);
#if defined(LARECOMP_MAC_NATIVE_ONLY)
  // The SDK will read the file and environment again after OnConfigure. Lock the
  // interactive renderer or headless driver so an unavailable saved driver cannot win that pass.
  REX_TRY_VOID(ls::LockMacNativeRenderer(settings, batch_, [](const auto& requested) {
    LARECOMP_APP_WARN("[renderer] gpu.driver = {} is unavailable on this Mac; using larecomp", requested);
  }));
#endif
  // MF: headless even when the player or launcher explicitly selected a driver. Keep the
  // renderer's own adapter/backend settings as inputs to the probe.
  if (batch_ == BatchMode::kProbeMachine) {
#if defined(LARECOMP_MAC_NATIVE_ONLY)
    // gpu.driver was already locked above; the registry rejects a second lock.
    for (const auto* driver : {"ui.driver", "apu.driver", "hid.drivers"}) {
#else
    for (const auto* driver : {"ui.driver", "apu.driver", "hid.drivers", "gpu.driver"}) {
#endif
      REX_TRY_VOID(settings.SetText(rex::SettingLayer::kLock, driver, "none"));
    }
    // A Vulkan start with either saved as DLSS would otherwise initialize Streamline inside
    // Device::Initialize. The probe reports only the early device and file verdicts.
    REX_TRY_VOID(settings.SetText(rex::SettingLayer::kLock, "mcla_gpu_upscaler", "off"));
    REX_TRY_VOID(settings.SetText(rex::SettingLayer::kLock, "mcla_gpu_frame_generation", "off"));
  }
  configured_ = true;
  return rex::Ok();
}

#include "mc_engine/online/server_browser/join_server_launch.inc"

// What the SDK does with a command line, minus its habit of stopping the start: each setting option goes to the registry at the
// command line layer (the same call, the same alias handling, the same precedence: the command line beats the file and the
// environment whatever the order), except the ones settings/cli_rules.h says cannot apply, which become one note each:
//   * a setting of a driver this run does not load (--d3d12_adapter=0 with gpu.driver = larecomp): judged by the four selector
//     settings as the SDK will see them (command line, then environment, then what the defaults and larecomp.toml gave);
//   * a name that is not a setting (no dot, not an alias); a --no- of a setting that is not a bool; a changed-meaning flag with no
//     usable value;
//   * a value the registry refuses (the setting keeps what it had).
// CHECK: a dotted name that no loaded module registers by the end of OnInit (a typo under a driver that is loaded) is still
// "unknown setting ... from CommandLine" in the SDK's App::ReportUnknownSettings and stops the start; only an SDK change closes that.
void LarecompApp::ApplyCommandLineSettings(rex::SettingsRegistry& settings) {
  if (cli_options_.empty()) return;
  namespace cli = larecomp::cli;

  const auto selector = [&](const char* name, const char* variable) {
    std::string current;
    if (auto found = settings.Find(name)) current = (*found)->GetText();
    return cli::EffectiveValue(cli::LastValueOf(cli_options_, name), rex::platform::GetEnvironmentValue(variable), current);
  };
  cli::Selection selection;
  selection.gpu = selector("gpu.driver", "REX_GPU_DRIVER");
  selection.apu = selector("apu.driver", "REX_APU_DRIVER");
  selection.hid = selector("hid.drivers", "REX_HID_DRIVERS");
  selection.ui = selector("ui.driver", "REX_UI_DRIVER");
#if defined(_WIN32)
  selection.windows = true;
#else
  selection.windows = false;
#endif

  struct RegistryLookup {
    rex::SettingsRegistry& registry;
    bool is_alias(std::string_view name) const { return registry.IsAlias(name); }
    std::string full_name(std::string_view name) const { return ls::ResolveName(name); }
    std::optional<bool> registered_is_bool(std::string_view full) const {
      auto found = registry.Find(full);
      if (!found) return std::nullopt;
      return (*found)->GetType() == rex::SettingType::kBool;
    }
  };
  const RegistryLookup lookup{settings};

  std::vector<std::string> candidates;  // for "did you mean": built on the first name nothing knows
  for (const cli::Option& option : cli_options_) {
    const cli::Decision decision = cli::Decide(option, selection, lookup);
    if (decision.verdict != cli::Verdict::kApply) {
      std::string note = decision.note;
      if (decision.verdict == cli::Verdict::kUnknown) {
        std::string typed = option.name;
        if (typed.starts_with("no-")) typed.erase(0, 3);
        if (candidates.empty()) {
          for (rex::SettingBase* setting : ls::AllSettings()) candidates.push_back(ls::FlatName(*setting));
        }
        if (const std::string closest = cli::ClosestName(typed, candidates); !closest.empty()) {
          note += " (did you mean " + closest + "?)";
        }
      }
      cli_notes_.push_back(std::move(note));
      continue;
    }
    for (const cli::Assignment& assignment : decision.set) {
      if (auto set = settings.SetText(rex::SettingLayer::kCommandLine, assignment.name, assignment.value); !set) {
        cli_notes_.push_back(cli::Spell(option) + " ignored: " + set.error().GetDescription());
      }
    }
  }
}

void LarecompApp::ApplyStartupDefaults(rex::SettingsRegistry&) {
  const auto def = [](const char* name, const std::string& value) {
    if (!ls::SetDefault(name, value)) {
      LARECOMP_APP_WARN("[settings] default {} = {} was not accepted (name not known yet or value refused)", name, value);
    }
  };

  // Mode defaults are applied before the shared helper chooses the batch drivers and returns. The prebuild therefore sees the
  // same startup upscaler variants as the interactive game without starting the renderer.
  if (ls::ApplyStartupDefaults(def, batch_)) return;

  // The audio output: the SDK's apu.driver. "larecomp" wraps the SDL3 driver and turns a device that does not open (or an SDL audio
  // system that does not start) into the SDK's own silent mix (audio_output.h); mcla_audio_output = null forces the silence.
  def("apu.driver", std::string(mcla::audio::kDriverName));

  // The renderer: the SDK's gpu.driver. Plume with no emulated GPU is the default; larecomp.toml, the command line, the hidden
  // DEBUG menu's RENDERER row, the compatibility renderer buttons (renderer_fallback.h) or the migration of an old file
  // (ApplyPlayerConfig) pick the SDK's Xenia GPU with any / d3d12 / vulkan.
  def("gpu.driver", std::string(mcla::native_gfx::nocp::kDriverName));

  // vsync false by default for maximum throughput (about 30% higher frame rate, no 15.625 ms quantization grid);
  // MCLA_VSYNC / MCLA_REFRESH_RATE still override as before.
  const char* vs = std::getenv("MCLA_VSYNC");
  def("gpu.vsync", (vs && *vs) ? vs : "false");
  const char* rr = std::getenv("MCLA_REFRESH_RATE");
  def("ui.video_mode_refresh_rate", (rr && *rr) ? rr : "60");

  // The game's own screen is 1280x720 whatever size the window is (game_screen.h).
  ls::PinGameScreen(def);

  // The window's title is the plain "LARecomp", as in 0.10. With ui.title empty the SDK (UIModule::Init, after this runs) names the
  // window "<app name> [rexglue-v<version>-<config>]"; a non-empty title here keeps that build label out, on both renderers and
  // every platform (the SDK's SDL window takes it at creation). A ui.title in larecomp.toml, the environment or the command line
  // still wins, as it is a higher layer.
  def("ui.title", "LARecomp");

  // The relay online play uses until the player picks another one: LARecomp's server, the host the default server list
  // (online_master_server) is on. Rate My Ride, the leaderboards and the weekly tournament go to the same host while online is
  // on. Online itself stays off by default. A mcla_online.server in larecomp.toml, the environment or the command line wins.
  // The SDK's own default is 127.0.0.1; the setting's owner may register later, and the value waits for it.
  def("mcla_online.server", "62.83.235.134:443");  // the official server's address: see mc_engine/online/server_alias.h

  const char* rtt = std::getenv("MCLA_TEX_RTT");
  def("gpu.xenos.texture_cache_memory_limit_render_to_texture", (rtt && *rtt) ? rtt : "64");
  def("gpu.anisotropic_override", "5");  // 16x unless larecomp.toml says otherwise

  // The Xenia GPU's own settings (the XENIA renderer only; a name whose owner is not loaded waits and is dropped).
  def("gpu.xenos.async_shader_compilation", "true");
  def("gpu.d3d12.bindless", "true");
  def("gpu.d3d12.readback_resolve", "false");
  def("gpu.vulkan.readback_resolve", "false");  // opened only around vinyls and photos (hooks/readback_window.cpp)
  def("gpu.xenos.readback_memexport_fast", "true");
  def("gpu.d3d12.allow_tearing", "true");
  const char* fetch = std::getenv("MCLA_ALLOW_INVALID_FETCH");
  def("gpu.xenos.allow_invalid_fetch_constants", (fetch && *fetch) ? fetch : "true");
  // The old submit_on_primary_buffer_end / vsync_fast_poll copies: gpu_vsync_fast_poll was never defined anywhere.
  def("gpu.d3d12.submit_on_primary_buffer_end", ls::submit_on_primary_buffer_end.Get() ? "true" : "false");
  SetXeniaHostDefaults();

  ls::ApplyInputDefaults(def);
  // hid.drivers stays at its default "sdl3" on every platform: the 0.10 default input_backend was "sdl" everywhere too
  // (names read from the SDK: src/hid/sdl3 registers "sdl3", src/hid/xinput registers "xinput"; ApplyPlayerConfig maps a
  // player's old input_backend line). A 'controller_toast_enable' default is gone: it was never defined (a silent FAIL in
  // 0.10), and the SDK's controller toast is not part of the title overlay set LARecomp adds.
  // The language choice is applied in OnInit (InitLanguageSetting): it needs the player's `language` line, which is not
  // read yet here.
}

// The emulated GPU's memory and CPU settings for this game (the XENIA renderer), unless the player set them.
void LarecompApp::SetXeniaHostDefaults() {
  static const char* const kDefaults[][2] = {
      {"gpu.xenos.render_target_max_height", "1024"},
      {"gpu.xenos.render_target_trim_seconds", "60"},
      {"gpu.xenos.memory_pressure_percent", "90"},
      {"gpu.xenos.shared_memory_hot_page_faults", "4"},
      {"gpu.xenos.shared_memory_hot_page_ms", "10000"},
      {"gpu.d3d12.hoist_shared_memory_uploads", "true"},
      // the resolve rules: custom vinyls baked into a 512x512 8_8_8_8 target, and the rain's four 128x128 32_32_FLOAT targets above 1x
      {"gpu.xenos.readback_resolve_rules", "len=1048576,pitch=512,height=512,fmt=6;addr=0x051A0000-0x051F7FFF"},
      {"gpu.xenos.resolve_unscaled_copy_rules", "len=131072,pitch=128,height=128,fmt=37"},
  };
  for (const auto& d : kDefaults) {
    (void)ls::SetDefault(d[0], d[1]);
  }
}

// The XENIA renderer's init-only adapter settings and texture cache limits. Asked from GetRequirements, after the log
// file is open, and only when that renderer is the one that runs: the native renderer probes no adapter here and never
// loads Vulkan on a Direct3D 12 start.
void LarecompApp::ApplyGraphicsProbeDefaults() const {
#if defined(LARECOMP_HAS_GPU)
  namespace vs = mcla::gpu::vulkan_start;
#if defined(_WIN32)
  constexpr bool kWindows = true;
#else
  constexpr bool kWindows = false;
#endif
  const std::string driver = larecomp::cvar::GetFlagByName("gpu.driver");
  const vs::Probes probes = vs::ProbesForDriver(driver, kWindows);
  if (!probes.d3d12 && !probes.vulkan) return;

  // Texture cache limits from the adapter's VRAM (a flat 2560/4096 is the whole of a 4 GB card): half the VRAM for the
  // hard ceiling, three quarters of that for the soft one, floored at the SDK stock and capped at 2560/4096.
  const uint32_t vram_mb = DetectVideoMemoryMB();
  const uint32_t hard_mb = vram_mb ? std::clamp<uint32_t>(vram_mb / 2, 768, 4096) : 2048;
  const uint32_t soft_mb = std::clamp<uint32_t>(hard_mb * 3 / 4, 384, 2560);
  MC_INFO("[gpu] adapter VRAM {} MB -> texture cache soft {} MB / hard {} MB", vram_mb, soft_mb, hard_mb);
  const auto env_or = [](const char* var, uint32_t fallback) {
    const char* v = std::getenv(var);
    return (v && *v) ? std::string(v) : std::to_string(fallback);
  };
  (void)ls::SetDefault("gpu.xenos.texture_cache_memory_limit_soft", env_or("MCLA_TEX_SOFT", soft_mb));
  (void)ls::SetDefault("gpu.xenos.texture_cache_memory_limit_hard", env_or("MCLA_TEX_HARD", hard_mb));

  // Which GPU the emulated GPU runs on: the number of the GPU the Plume renderer would use (gpu.h XeniaAdapterIndex),
  // for the API it itself will use.
  const std::string adapter_name = ls::mcla_gpu_adapter.Get();
  if (probes.d3d12) {
    if (const int d3d12 = mcla::gpu::XeniaAdapterIndex(false, adapter_name); d3d12 >= 0) {
      (void)ls::SetDefault("gpu.d3d12.adapter", std::to_string(d3d12));
    }
  }
  if (probes.vulkan) {
    if (const int vulkan = mcla::gpu::XeniaAdapterIndex(true, adapter_name); vulkan >= 0) {
      (void)ls::SetDefault("gpu.vulkan.device", std::to_string(vulkan));
    }
  }
#endif
}

// The default of app.user_root, as in 0.10: <Documents>\larecomp (rex::platform::GetUserFolder() is Documents on Windows and the XDG
// data home elsewhere, the folder the old SDK's GetUserFolder() gave), the cache under it. The SDK's own default is
// <app root>\user, which would leave every existing player's saves, identity key, remembered game folder and shader cache behind:
// this is the default of the TITLE layer, so a user_data_root / cache_root the player wrote (file, environment, command line)
// still wins. A cache_root default that names the user folder as {app.user_root} follows a player's own user_data_root.
// When Documents cannot be written (Controlled Folder Access lets unknown programs read Documents but not write there, and the
// SDK's shader storage then throws while creating cache\) the folder is %LOCALAPPDATA%\larecomp instead; a marker keeps that
// choice, so lifting the block later does not split the saves. The copy of what is already in Documents is MoveUserDataIfNeeded.
void LarecompApp::ChooseUserFolder() {
  rex::PathSettings& paths = rex::GetPathSettings();
  const std::filesystem::path user_folder = rex::platform::GetUserFolder();
  const std::filesystem::path documents = user_folder.empty() ? std::filesystem::path() : user_folder / "larecomp";
  const std::filesystem::path fallback = LocalUserFolder();
  std::filesystem::path chosen = documents;
  if (!fallback.empty()) {
    std::error_code ec;
    const bool moved_before = std::filesystem::exists(fallback / ".moved_from_documents", ec);
    if (documents.empty() || moved_before || !CanWriteTo(documents)) {
      if (CanWriteTo(fallback)) {
        chosen = fallback;
      } else {
        path_notes_.push_back("cannot write to '" + documents.string() + "' nor to '" + fallback.string() +
                              "'; saves and the shader cache will fail");
      }
    }
  }
  if (chosen.empty()) {
    return;  // the SDK's default (<app root>\user) stays: nothing better is known on this platform
  }
  (void)paths.user_root.Set(chosen);
  (void)paths.cache_root.SetText(rex::SettingLayer::kTitle, "{app.user_root}/cache");
}

// -----------------------------------------------------------------------------------------------------------------
// Linux (Steam and the Steam Deck stop a game with SIGTERM, a terminal's Ctrl+C is SIGINT, closing the terminal SIGHUP): the three end the game
// the way the pause menu's QUIT does, rex::app::RequestShutdown(0): the frame loop ends, Run returns, StopBeforeTitleEnds does the close work
// (saves finished, devices given back), then the SDK's Shutdown. The SDK's App::Init already did that for SIGINT and SIGTERM and says nothing
// in the log; this adds SIGHUP, a log line, and an exit for a quit that hangs: a signal later than a quarter of a second after the first ends
// the process at once (os/shutdown_signals.h has the rule). Nothing on Windows (the SDK's console handler does Ctrl+C there).
//
// The helper thread outlives the app (a second Ctrl+C has to work during the shutdown too), so once OnShutdown has begun its callbacks stop
// using the logger, which rex::Stop takes away a moment later: a signal in that time still asks for the shutdown (already under way) or,
// as a later one, ends the process, both without a log line.
// CHECK: OnShutdown does not run when Init failed; a signal in the last moments of such a start may still log after the logger is gone.
static std::atomic<bool> g_termination_log_closed{false};

static void InstallTerminationSignals() {
  larecomp::os::ShutdownSignalActions actions;
  actions.quit = [](int signal) {
    if (!g_termination_log_closed.load(std::memory_order_acquire)) {
      LARECOMP_APP_INFO("[quit] {} received: closing the game like the window's close button does", larecomp::os::ShutdownSignalName(signal));
    }
    rex::app::RequestShutdown(0);
  };
  actions.force = [](int signal) {
    if (!g_termination_log_closed.load(std::memory_order_acquire)) {
      LARECOMP_APP_ERROR("[quit] {} received again: ending the process now", larecomp::os::ShutdownSignalName(signal));
      if (auto* logger = rex::AppInterfaces::Get<rex::ILogger>()) logger->Flush();
    }
    larecomp::EndProcessNow(128 + signal);  // the status a shell shows for a process that a signal ended
  };
  if (larecomp::os::InstallShutdownSignals(std::move(actions))) {
    LARECOMP_APP_INFO("[quit] SIGTERM, SIGINT and SIGHUP close the game like the window's close button does; a second one ends it at once");
  }
}

static void PublishWindowSize(rex::ui::IUISystem& ui);

rex::Result<void> LarecompApp::OnInit() {
  // The SDK has finished loading the file. Store the legacy words in their
  // canonical form so the menu, export and next configuration save agree.
  auto& mirrors = larecomp::settings::mcla_gpu_side_mirrors;
  const std::string mirror_value = mirrors.Get();
  const std::string_view canonical_mirror = mcla::gpu::mirror_setting::CanonicalWord(mirror_value);
  if (canonical_mirror != mirror_value) {
    REX_TRY_VOID(mirrors.SetText(mirrors.GetLayer(), canonical_mirror));
  }
  ls::MigrateGraphicsPresetIds();
  // The window is open, the systems run, app.* is frozen. The order below is the order the 0.10 start-up had.
  settings_config_path_ = rex::GetPathSettings().config_file.Get();
  NoteCrashLogFile();  // Linux: the crash reports append to the SDK's log file by name (the second half of the logger is in OnTitleLaunch)
  // For the record of a try (gpu/renderer_retry.h). Asked now: before this the log is not open, and a copy of the game started later
  // opens a newer one, which LarecompLogFile would name.
  session_log_ = larecomp::profiles::Utf8FromPath(LarecompLogFile());
  if (const auto error = larecomp::settings_ui::TakeSettingsUiRefreshError(); !error.empty())
    LARECOMP_APP_WARN("[settings] Could not refresh the settings catalog: {}", error);
  // What the fast exit (exit_fast.h) runs before it ends the process: writers whose destructor used to finish their file. Everything else that
  // writes, including the settings file, career save and log, finish during orderly shutdown before this point.
  larecomp::exitfast::AddFlush("state log", &mc::cinematic::statelog::CloseForExit);
  larecomp::exitfast::AddFlush("free camera recording", &mc::cinematic::FreecamStopForExit);
  larecomp::exitfast::AddFlush("trailer take's WAV", &mc::cinematic::capture_audio::CloseForExit);  // a take cut by the close: the real sizes into its header
  for (const auto& note : path_notes_) LARECOMP_APP_WARN("Game data: {}", note);
  path_notes_.clear();
  // The command line options that could not be used (one line each; the start goes on): ApplyCommandLineSettings, PrepareCommandLine.
  for (const auto& note : cli_notes_) LARECOMP_APP_WARN("[cli] {}", note);
  cli_notes_.clear();

  // Where the shader packs and the driver's pipeline cache live: decided BEFORE the batch modes return, so that --build_shader_packs and
  // --precache_pipelines (the launcher's setup) work in the folders the game's own start will use (0.10 did it in OnConfigurePaths, ahead
  // of the batch run; here it came after it and a batch run built the packs where the game never looked: 2026-11-19).
  larecomp::shaderbuild::ConfigurePackFolder(rex::GetPathSettings().cache_root.Get());
  // MF: no pipeline cache setup, title or window is needed for this action.
  if (batch_ == BatchMode::kProbeMachine) {
    rex::app::RequestShutdown(larecomp::machine::Probe(CurrentPaths(), machine_output_));
    return rex::Ok();
  }
  PinDriverShaderCache(rex::GetPathSettings().cache_root.Get());

  if (batch_ != BatchMode::kNone) {
    RunBatchMode();  // asks for a shutdown with the exit code; nothing else of the start-up happens
    return rex::Ok();
  }

  const auto cpu_limit = larecomp::settings::cpu_limit_lp.Get();
#if defined(__linux__)
  if (cpu_limit != 0) {
    // A guest thread can otherwise replace its inherited Linux affinity mask through the SDK.
    auto& ignore_affinities = GetTitleRuntime().GetRuntimeSettings().ignore_thread_affinities;
    if (auto locked = ignore_affinities.Lock(true); !locked) {
      LARECOMP_APP_WARN("[threading] cpu_limit_lp={}: could not disable guest affinity ({})",
                        cpu_limit, locked.error().GetDescription());
    } else {
      mc::LimitLogicalProcessors(cpu_limit);
    }
  }
#else
  mc::LimitLogicalProcessors(cpu_limit);
#endif

#if defined(_WIN32)
  SYSTEM_POWER_STATUS power{};
  const char* ac_line = "unknown";
  if (GetSystemPowerStatus(&power)) {
    if (power.ACLineStatus == 0) ac_line = "offline";
    if (power.ACLineStatus == 1) ac_line = "online";
  }
  LARECOMP_APP_INFO("[power] AC line {} at startup", ac_line);
#endif

  InstallTerminationSignals();  // Linux: from here on, before the long steps (the boot build pumps the frame loop and ends on a quit)
  MoveUserDataIfNeeded();
  // Complete the legacy camera conversion before any settings page can open.
  larecomp::keyboard::PrepareCameraBindings();
  larecomp::keyboard::StepBackRadioKeys();

  // Errors flush immediately; other lines are flushed by the one-second logger timer.
  larecomp::InitDebugMenu();  // the command line, the environment and larecomp.toml are all read by now
  larecomp::driver_pin::SetEnabled(ls::mcla_pin_driver_helper.Get());
  // The game's language: LARecomp's `language` choice becomes the console's user language before the title launches
  // (kernel.user_language is kLockedInGame: writable until then). Needs the player's `language` line, so not before OnInit.
  InitLanguageSetting();

  // The game files: when nothing valid is set, look around as the 0.10 start-up did; the wizard handles the rest.
  rex::kernel::TitlePaths& tp = GetTitleRuntime().GetTitlePaths();
  if (!IsValidGameRoot(tp.game_root.Get())) {
    std::vector<std::string> notes;
    if (auto found = FindGameRoot(rex::GetPathSettings().user_root.Get(), notes, remembered_install_rejected_);
        !found.empty()) {
      LARECOMP_APP_INFO("Game data: startup search found the game files");
      (void)tp.game_root.Set(found);
    } else if (tp.game_root.Get().empty()) {
      (void)tp.game_root.Set(rex::platform::GetExecutableFolder() / "assets");  // the historical default: IsGameInstalled fails there
    }
    for (const auto& n : notes) LARECOMP_APP_WARN("Game data: {}", n);
  }

  larecomp::PrepareProfileChoice(rex::GetPathSettings().user_root.Get(), restarted_by_game_);
  larecomp::identity::SetUserDataRoot(rex::GetPathSettings().user_root.Get());
  larecomp::impulse::EarlyInit();  // before anything starts this executable's SDK joystick layer
  larecomp::wheel::EarlyInit();    // the wheel settings and the wheel thread

  mc::EnableHighResTimer();
  larecomp::os::SetLogCallback([](const std::string& line) { LARECOMP_APP_INFO("{}", line); });
  larecomp::shaderpack::SetLogCallback([](larecomp::shaderpack::LogLevel level, const std::string& line) {
    if (level == larecomp::shaderpack::LogLevel::kError) LARECOMP_APP_ERROR("{}", line);
    else if (level == larecomp::shaderpack::LogLevel::kWarn) LARECOMP_APP_WARN("{}", line);
    else LARECOMP_APP_INFO("{}", line);
  });
  // Thread QoS (debug cvar thread_qos): after the timer call, which it leaves alone. A level of 0 and every OS without the call log one line and do nothing.
  for (const std::string& line : larecomp::os::StartQos(ls::thread_qos.Get())) LARECOMP_APP_INFO("{}", line);
  larecomp::uievents::AddFocusHandler(&OnFocusForThreadQos);
  MCLA_StartInputProbe();
  larecomp::devwatch::Start();  // which controllers are plugged in (the OS tells us; the first list on a thread of its own)

  StartOverlays();

  ui_listener_ = GetUI().AddEventListener(*this);  // resize, focus, close
  PublishWindowSize(GetUI());  // the window is open: its real size, whether or not a resize event follows

#if defined(LARECOMP_HAS_GPU)
  // The Plume renderer starts BEFORE LaunchTitle: LaunchTitle runs the first-launch profile prompt and the DLC folder
  // install (WP-C3), and both must draw. It takes the window from IUISystem::GetNativeWindow and draws the overlays
  // with IUISystem::DrawOverlays(its IOverlayRenderer) on its own render thread.
  rex::log::Flush();  // every line up to here is on disk before the first graphics call of this start
  if (mcla::native_gfx::nocp::WantNoCommandProcessor() && mcla::gpu::Enabled()) {
    // Two starts in a row that never got going (ended from outside: a crash, a kill) offer the compatibility renderer, once. The watch
    // counts this start as unfinished until the game has presented its frames or closes by itself (renderer_fallback.h StartWatch).
#if !defined(__APPLE__)
    if (OfferCompatibilityRendererAfterCrashes()) {
      return rex::Err(rex::ErrorCategory::kRuntime, "the compatibility renderer was chosen at the start; the game starts again");
    }
#endif
#if defined(LARECOMP_DEV_TOOLS)
    // The compare keys (a developer tool, CMake -DLARECOMP_DEV_TOOLS=ON): F1 flicks the selected graphics effect off and on to see
    // what it does, F12 selects the next effect.
    mcla::compare::Start(GetUI());
#endif
    larecomp::shaderbuild::InstallStartupGate(tp.game_root.Get());
    // The city pack (ray traced city shadows): the renderer is told how it stands and may ask for a background build when it wants it and it is missing or stale (larecomp_city_pack.h).
    larecomp::citypackbuild::InstallRendererHooks(tp.game_root.Get());
    auto window = GetUI().GetNativeWindow();
    if (!window) {
      return rex::Err(rex::ErrorCategory::kRuntime, "the Plume renderer needs the window and it is not open");
    }
    if (trying_normal_renderer_) {
      mcla::gpu::RefuseWithoutAsking();  // the try after an update goes back by itself
    }
    // CHECK (L5/L6): mcla::gpu::Startup(IUISystem&, const NativeWindow&) is the new signature (was window, app_context, drawer).
    if (!mcla::gpu::Startup(GetUI(), *window)) {
      // The box (renderer.cpp Startup) has told the player why: no second one from the SDK, and this is not a crash. A player who took
      // its offer gets the compatibility renderer set and the game started again; this process only has to end.
      mcla::gpu::fallback::Watch().Finish();
      start_told_player_.store(true, std::memory_order_release);
      if (mcla::gpu::StartupChoseCompatibilityRenderer()) {
        SwitchToCompatibilityRenderer();
      }
      return rex::Err(rex::ErrorCategory::kRuntime, "the Plume renderer could not start");
    }
    // Device startup and the RT benchmark have supplied the facts for the first-start preset.
    mcla::gpu::gfx_preset::Start(preset_file_facts_, settings_config_path_);
  }
#endif

  // MF: publish the device facts now; asynchronous providers can finish during setup.
  const auto machine_paths = CurrentPaths();
  machine_facts_.Tick(&machine_paths);
  BeginSetupStep();
  return rex::Ok();
}

// The window's overlays and hotkeys on rexglue 0.11 (mc_engine/ui/overlay_support.h says how they are written). UI thread, the
// window open, before the renderer starts.
//   * the theme (fonts, style) goes in first: InstallMclaTheme adds the dialog that keeps it (imgui_theme.h);
//   * the SDK's own overlays that sit on the keys of LARecomp's (debug F3, settings F4, achievements F7) are unbound: their
//     bind is the setting ui.bind.<name> and an empty text is "no key". A player's own value for them (the file, the command
//     line) is a higher layer and still wins;
//   * the SDK's console (the grave accent key, ui.bind.console) is a developer tool: only a build with LARECOMP_DEV_TOOLS
//     (the CMake option, off by default) keeps its key. Any other build locks the bind to "no key" at the lock layer, which
//     no file, environment or command-line value can replace, so a player has no console. The overlay itself is still made
//     by the SDK (it registers its standard overlays itself), but nothing can open it;
//   * LARecomp's overlays and hotkeys are OverlayConfig entries: the name makes the setting ui.bind.<name>, which is the old
//     bind_<name> cvar (sdk_names.inc maps the three overlays; the rows for the others are listed in the report of WP-L2B).
void LarecompApp::StartOverlays() {
  rex::ui::IUISystem& ui = GetUI();
  mcla::ui::InstallMclaTheme(ui);

  rex::SettingsRegistry& settings = REX_SETTINGS();
  for (const char* name : {"ui.bind.debug", "ui.bind.settings", "ui.bind.achievements"}) {
    if (auto set = settings.SetText(rex::SettingLayer::kTitle, name, ""); !set) {
      LARECOMP_APP_WARN("[ui] the SDK's key {} could not be freed for LARecomp's overlay: {}", name, set.error().GetDescription());
    }
  }
#if !defined(LARECOMP_DEV_TOOLS)
  if (auto locked = settings.SetText(rex::SettingLayer::kLock, "ui.bind.console", ""); !locked) {
    LARECOMP_APP_WARN("[ui] the SDK's console key could not be removed: {}", locked.error().GetDescription());
  }
#endif

  mcla::ui::SetSettingsConfigPath(settings_config_path_);
  using Hotkey = std::unique_ptr<rex::ui::IDialog> (*)(rex::ui::IUISystem&);
  std::vector<rex::ui::OverlayConfig> overlays;
  overlays.push_back(mcla::ui::DebugOverlayConfig());                                                  // F3: telemetry card
  overlays.push_back(mcla::ui::SettingsOverlayConfig());                                               // F4: settings
  overlays.push_back(mcla::ui::AchievementsOverlayConfig());                                           // F7: achievement list
  overlays.push_back(mcla::ui::DirectorOverlayConfig());                                               // Ctrl+F12: the Director panel (the setting mcla_director_panel)
  overlays.push_back({"mod_browser", {rex::VirtualKey::kNone}, static_cast<Hotkey>(&mcla::ui::MakeHotkey<&larecomp::ModBrowserKeyPressed>)});
  overlays.push_back({"server_browser", {rex::VirtualKey::kNone}, static_cast<Hotkey>(&mcla::ui::MakeHotkey<&larecomp::ServerBrowserKeyPressed>)});
  overlays.push_back({"identity", {rex::VirtualKey::kNone}, static_cast<Hotkey>(&mcla::ui::MakeHotkey<&larecomp::IdentityKeyPressed>)});
  // The chat of an online session. A development build has the SDK's console on the grave key, so chat takes Ctrl there.
#if defined(LARECOMP_DEV_TOOLS)
  const rex::KeyChord chat_key{rex::VirtualKey::kOem3, rex::KeyModifiers::kCtrl};
#else
  const rex::KeyChord chat_key{rex::VirtualKey::kOem3};
#endif
  overlays.push_back({"chat", chat_key, static_cast<Hotkey>(&mcla::ui::MakeHotkey<&larecomp::ChatKeyPressed>)});
  overlays.push_back({"friends", {rex::VirtualKey::kF6}, static_cast<Hotkey>(&mcla::ui::MakeHotkey<&larecomp::FriendsKeyPressed>)});
  overlays.push_back({"map_warp", {rex::VirtualKey::kF9}, static_cast<Hotkey>(&mcla::ui::MakeHotkey<&MapWarpKeyPressed>)});
#if defined(LARECOMP_HAS_GPU)
  // The keys of the Plume renderer (they do nothing without it): F2 texture dump, F10 raw frame trace, F11 RenderDoc capture.
  if (mcla::native_gfx::nocp::WantNoCommandProcessor() && mcla::gpu::Enabled()) {
    overlays.push_back({"gpu_texture_dump", {rex::VirtualKey::kF2}, static_cast<Hotkey>(&mcla::ui::MakeHotkey<&TextureDumpKeyPressed>)});
    overlays.push_back({"gpu_trace_next", {rex::VirtualKey::kF10}, static_cast<Hotkey>(&mcla::ui::MakeHotkey<&mcla::gpu::RequestFrameTrace>)});
    overlays.push_back({"gpu_renderdoc_capture", {rex::VirtualKey::kF11}, static_cast<Hotkey>(&mcla::ui::MakeHotkey<&mcla::gpu::RequestRenderDocCapture>)});
#if defined(LARECOMP_DEV_TOOLS)
    overlays.push_back(mcla::ui::DirectorPresetOverlayConfig());                                        // Ctrl+F1: preview the next graphics preset
    overlays.push_back(mcla::compare::KeyOverlayConfig());                                             // F1: the compare key
    overlays.push_back(mcla::compare::SelectKeyOverlayConfig());                                       // F12: selects the effect it flips
#endif
  }
#endif
  if (auto added = ui.AddOverlays(overlays); !added) {
    LARECOMP_APP_ERROR("[ui] the overlays were not added, so no F-key menu works: {}", added.error().GetDescription());
  }
  // Every session this game registers carries its online version; the relay reads one without it as version 1.
  // Which one depends on the server, and is chosen again for each.
  larecomp::online::StartVersion();
  larecomp::online::StartNameResolver();  // the online client never waits long for a name server
  larecomp::StartChat(ui);              // the chat box of an online session (draws nothing outside one)
  larecomp::friends::Start();           // the friend list; idle while offline
  mcla::ui::StartControllerToasts(ui);  // the connect / disconnect panels (always on the screen's list, drawing nothing between pads)
  mcla::ui::StartDirectorPanel(ui);     // the Director panel's dialog (always on the list; draws nothing and asks for no repaint while mcla_director_panel is off)
  mcla::display::Initialize(ui);        // the DISPLAY MODE rows: follows the fullscreen / resolution settings (0.10 did this in SetupPresentation)
  mcla::display::SetWindowIcon(ui);     // Linux: the app icon on the SDL window (Windows takes it from the exe's resources, larecomp.rc)
}

// The window's client size for the ultrawide maths: physical pixels, from the native window (the video mode is the title's, not the window's).
static void PublishWindowSize(rex::ui::IUISystem& ui) {
#if defined(LARECOMP_HAS_GPU)
  if (auto window = ui.GetNativeWindow()) {
    uint32_t width = 0, height = 0;
    mcla::gpu::GetWindowPixelSize(*window, width, height);
    if (width && height) {
      mc::ultrawide::SetWindowSize(width, height);
      return;
    }
  }
#endif
  if (const auto mode = ui.GetVideoMode(); mode.width) mc::ultrawide::SetWindowSize(mode.width, mode.height);
}

// The user folder moved by ChooseUserFolder: bring what is already in Documents over (reading it is allowed), without
// the cache, which is rebuilt. A marker keeps the choice, so lifting the block later does not split the saves.
void LarecompApp::MoveUserDataIfNeeded() {
  const std::filesystem::path fallback = LocalUserFolder();
  const std::filesystem::path now = rex::GetPathSettings().user_root.Get();
  if (fallback.empty() || now != fallback) return;
  const std::filesystem::path marker = fallback / ".moved_from_documents";
  std::error_code ec;
  if (std::filesystem::exists(marker, ec)) {
    LARECOMP_APP_WARN("Game data: user data in '{}' (moved there from Documents on an earlier run)", fallback.string());
    return;
  }
  const std::filesystem::path documents = rex::platform::GetUserFolder() / "larecomp";  // where ChooseUserFolder looked first
  size_t copied = 0;
  if (std::filesystem::is_directory(documents, ec)) {
    for (const auto& entry : std::filesystem::directory_iterator(documents, ec)) {
      if (entry.path().filename() == "cache") continue;
      std::filesystem::copy(entry.path(), fallback / entry.path().filename(),
                            std::filesystem::copy_options::recursive | std::filesystem::copy_options::skip_existing, ec);
      if (!ec) ++copied;
    }
  }
  { std::ofstream(marker) << documents.string() << '\n'; }
  LARECOMP_APP_WARN("Game data: '{}' cannot be written; user data moved to '{}', {} item(s) copied", documents.string(),
                    fallback.string(), copied);
  GetUI().ShowMessage(rex::MessageType::kWarning, "LARecomp",
                      "LARecomp cannot save to\n" + documents.string() + "\n\nYour saves are kept in\n" + fallback.string() +
                          "\ninstead, and the ones already there were copied over. Nothing else to do.");
}

larecomp::Paths LarecompApp::CurrentPaths() {
  larecomp::Paths p;
  rex::PathSettings& ps = rex::GetPathSettings();
  p.user_root = ps.user_root.Get();
  p.cache_root = ps.cache_root.Get();
  p.config_file = ps.config_file.Get();
  rex::kernel::TitlePaths& tp = GetTitleRuntime().GetTitlePaths();
  p.game_root = tp.game_root.Get();
  p.update_root = tp.update_root.Get();
  p.metadata_root = tp.metadata_root.Get();
  return p;
}

// -----------------------------------------------------------------------------------------------------------------
// The first-launch wizards, between Init and LaunchTitle. Each is asynchronous (an IDialog the UI system draws); the
// main loop calls RunSetupFrame until SetupPending() is false. Order as in 0.10: the save first (the save check and the
// content manager both key on the profile name it settles), then the game files, then the save import offer.
bool LarecompApp::SetupPending() const { return step_ != SetupStep::kDone; }

void LarecompApp::BeginSetupStep() {
  step_started_ = false;
  step_done_ = false;
}

bool LarecompApp::RunSetupFrame() {
  if (!RunFrame()) return false;
  machine_facts_.Tick();  // MF
  if (step_ == SetupStep::kDone) return true;
  rex::ui::IUISystem& ui = GetUI();
  const auto advance = [this](SetupStep next) {
    step_ = next;
    BeginSetupStep();
  };
  // "done" callbacks come from a dialog's own draw: they only set a flag, the step is left here, outside the draw.
  switch (step_) {
    case SetupStep::kRendererNotice:
      if (!step_started_) {
        step_started_ = true;
        if (!ShowRendererNotice()) step_done_ = true;
      }
      if (step_done_) {
        if (renderer_notice_answer_ == 1) {
          renderer_notice_answer_ = 0;
          const bool written =
              mcla::gpu::retry::BackToNormal(ConfigFilePath(), larecomp::kBuildCommit, ls::FileCompatibilityDriver);
          if (written && mcla::RelaunchGame()) {
            LARECOMP_APP_INFO("[renderer] back to the normal renderer as asked; starting the game again");
            rex::app::RequestShutdown(0);
            return false;
          }
          LARECOMP_APP_ERROR("[renderer] {}", written ? "larecomp.toml is changed, but the game could not be started again"
                                                      : "could not change larecomp.toml");
          ui.ShowMessage(rex::MessageType::kError, "LARecomp",
                         mcla::gpu::fallback::NoticeFailureText(written));
        }
        advance(SetupStep::kProfile);
      }
      break;
    case SetupStep::kProfile:
      if (!step_started_) {
        step_started_ = true;
        // Seeds kernel.user_name (so the SDK's own prompt, which would save larecomp.toml in its own format, stays shut)
        // and writes the choice as flat lines of larecomp.toml. A first run with no save and no name asks here too.
        if (!larecomp::ShowProfilePicker(ui, CurrentPaths(), [this] { step_done_ = true; })) step_done_ = true;
      }
      if (step_done_) advance(SetupStep::kInstall);
      break;
    case SetupStep::kInstall:
      if (!step_started_) {
        step_started_ = true;
        larecomp::Paths paths = CurrentPaths();
        if (larecomp::IsGameInstalled(paths.game_root)) {
          step_done_ = true;
        } else {
          bool attempted = false;
          if (larecomp::TryAutomatedIsoInstall(paths, attempted)) {
            step_done_ = true;  // installed unattended
          } else if (attempted) {
            rex::app::RequestShutdown(1);
            return false;
          } else {
            // The folder the player installed to becomes the game root (title.game_root is kLockedInGame: writable until
            // LaunchTitle); the next step and the SDK's LaunchTitle read it from there.
            larecomp::ShowRexglueIsoInstallWizard(
                ui, paths, remembered_install_rejected_, [this](larecomp::Paths installed) {
                  if (auto set = GetTitleRuntime().GetTitlePaths().game_root.Set(installed.game_root); !set) {
                    LARECOMP_APP_WARN("Game install: title.game_root could not be set to '{}': {}",
                                      installed.game_root.string(), set.error().GetDescription());
                  }
                  step_done_ = true;
                });
          }
        }
      }
      if (step_done_) advance(SetupStep::kSaveOffer);
      break;
    case SetupStep::kSaveOffer:
      if (!step_started_) {
        step_started_ = true;
        if (restarted_by_game_ || larecomp::SaveAlreadyPresent(CurrentPaths().user_root) ||
            !larecomp::ShowSaveImportWizard(ui, CurrentPaths(), [this] { step_done_ = true; })) {
          step_done_ = true;  // skipping is fine: the game creates a new save on its own
        }
      }
      if (step_done_) advance(SetupStep::kDone);
      break;
    case SetupStep::kDone:
      break;
  }
  return true;
}

// -----------------------------------------------------------------------------------------------------------------
// --build_shader_packs / --precache_pipelines (the launcher's setup): no window, no renderer, no runtime. The paths and
// the config are final and logging is up, so the folders are the ones the game itself will use.
// CHECK: the exe is a GUI program (WIN32): stdout reaches a parent only through a pipe the parent made (the launcher does).
void LarecompApp::RunBatchMode() {
  const std::filesystem::path game_root = GetTitleRuntime().GetTitlePaths().game_root.Get();
  int code = 0;
  if (batch_ == BatchMode::kBuildShaderPacks) {
    code = larecomp::shaderbuild::RunCommandLine(game_root);
  } else if (batch_ == BatchMode::kPrecachePipelines) {
    code = larecomp::pipelinebuild::RunCommandLine(game_root);
  } else if (batch_ == BatchMode::kBuildCityPack) {
    code = larecomp::citypackbuild::RunCommandLine(game_root);
  } else if (batch_ == BatchMode::kBuildCityHit) {
    code = larecomp::citypackbuild::RunBuildHitCommandLine(game_root);
  } else if (batch_ == BatchMode::kCheckCityHit) {
    code = larecomp::citypackbuild::RunCheckHitCommandLine(game_root, ls::check_city_hit_deep.Get());
  }
  // The city actions given with another one: after it, each when everything before it succeeded, in the order the files depend on each other (the pack, the hit data over it, the check of
  // the hit data); their own @citypack lines come after the first action's lines, each action ending with its own result line (city_pack_rules.h PlanActions).
  if (also_build_city_pack_ && code == 0) {
    code = larecomp::citypackbuild::RunCommandLine(game_root);
  }
  if (also_build_city_hit_ && code == 0) {
    code = larecomp::citypackbuild::RunBuildHitCommandLine(game_root);
  }
  if (also_check_city_hit_ && code == 0) {
    code = larecomp::citypackbuild::RunCheckHitCommandLine(game_root, ls::check_city_hit_deep.Get());
  }
  // 0.10 also ran the pipeline pre-cache after the packs when both were given: main passes both as one mode in that
  // case (kBuildShaderPacks then kPrecachePipelines), see main.cpp.
  rex::app::RequestShutdown(code);
}

// -----------------------------------------------------------------------------------------------------------------
// Between TitleRuntime::Load and the start of the guest. What 0.10 did in OnPostLoadXexImage, OnPostSetup and
// LaunchModule: the achievement labels, the hooks' environment, then the shader packs and the mod/music build behind
// the progress popup, then the hooks.
rex::Result<void> LarecompApp::OnTitleLaunch(rex::kernel::TitleRuntime& title) {
  title_ = &title;
  mcla::ui::SetAchievementManager(&title.GetAchievementManager());  // the F7 list
  g_guest_mem = title.GetMembase().GetBase();
  LARECOMP_APP_INFO("base memory: 0x{:016X}", reinterpret_cast<std::uintptr_t>(g_guest_mem));
  // Linux: the second half of the crash logger goes in HERE and not in OnInit. The SDK puts its own SIGSEGV callback (the guest write
  // watches the GPU caches rely on, the register blocks) on rex::platform::ExceptionHandler's list while TitleRuntime::Load makes the
  // guest memory, and the list is called in the order it was filled: the logger's callback, which treats every fault it sees as a crash,
  // has to come after it (crash_handler.cpp). In OnInit it came before, and the first write to a watched guest page killed the game
  // (Linux boot check 2026-11-21: SIGSEGV SEGV_ACCERR on a guest store ~30 s in). Windows: arms the hidden crash test.
  InstallCrashLoggerAfterRuntime();
  larecomp::title_memory::Start(title);

  // The achievement labels from the resource embedded in the exe, layered over the XDBF ones by id.
  // (LoadAchievementMetadata works on rex::xam::IAchievementManager: it lists the catalog the XDBF filled and registers
  // the layered entries back.) In a language the game itself speaks, its own texts stay.
  const bool own_texts = larecomp::TitleHasPlayersLanguage(title.GetTitleXDBF().get());
#ifdef _WIN32
  if (HMODULE mod = GetModuleHandleW(nullptr)) {
    if (HRSRC res = FindResourceA(mod, "ACHIEVEMENTS_TOML", RT_RCDATA)) {
      HGLOBAL handle = LoadResource(mod, res);
      const DWORD size = SizeofResource(mod, res);
      const char* bytes = handle ? static_cast<const char*>(LockResource(handle)) : nullptr;
      if (bytes && size) {
        larecomp::LoadAchievementMetadata(title.GetAchievementManager(), std::string_view(bytes, size), own_texts,
                                          "<embedded achievements.toml>");
      }
    }
  }
#else
  {
    std::ifstream in(rex::platform::GetExecutableFolder() / "assets" / "achievements.toml", std::ios::binary);
    if (in) {
      const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
      larecomp::LoadAchievementMetadata(title.GetAchievementManager(), text, own_texts, "assets/achievements.toml");
    }
  }
#endif

  // The identity's XUID has to reach the profile before the guest first asks for it: ApplyProfileIdentity calls
  // UserProfile::set_xuid on TitleRuntime::GetUserProfile() (REX_RUNTIME() is set from the end of Load, so it is valid here).
  larecomp::identity::ApplyProfileIdentity();

  // The stub safety net of 0.10 (about 1.7 million unmapped addresses registered as logging no-ops, so an unmapped indirect
  // call is a logged no-op rather than a crash) needs FunctionDispatcher::SetFunction, which a TitleRuntime does not give
  // out. It was a debug net (stubs.txt stays empty in practice); the one functional entry, the disc error handler, is a
  // manifest hook now (MCLA_DiscErrorBypass). On 0.11 an unmapped indirect call is NOT a logged no-op: ResolveFunction hands
  // back InvalidFunctionTrap, which logs "Call to invalid or unregistered function at guest address 0x..." as a fatal
  // (REXCPU_FATAL: flush and abort). Accepted: the net never caught anything, and the log names the address.

  // The F3 overlay's "Guest: FPS": nothing in the SDK counts guest frames without a command processor, so the swap hook
  // supplies them (nocp_app.h GuestFrameStats; IGraphicsSystem::GetFrameStats counts the same swaps through WaitForFrame).

  // No OnTitleExit listener here: TitleRuntime holds one, TitleApp registers it just before this call, and it brings the event to
  // LarecompApp::OnTitleExit. A second registration replaces it, and the game's own request to start again went nowhere.

  // After the SDK has installed what the DLC folder holds, before the boot build and the game read the content.
  mc::modloader::HideUnplayableContent(title.GetContentManager(), rex::GetPathSettings().user_root.Get());

  if (!RunBootBuild(title)) {
    // RunBootBuild ends this way only when the player closed the window or pressed QUIT on the dialog that said why the build
    // failed (ShowFailure): the start has to stop, with nothing more to tell. The SDK reports an Err from here in a modal box, which a
    // player had to click away after choosing QUIT (and which held the process open until the close watchdog ended it).
    boot_build_ended_by_player_.store(true, std::memory_order_release);
    return rex::Err(rex::ErrorCategory::kRuntime, "the boot build was cancelled or failed");
  }
  return rex::Ok();
}

// The SDK shows an error of a lifecycle step in a modal box (TitleApp::ReportError). After the player ended the boot build themselves
// (OnTitleLaunch above) the log line is all there is: the dialog they chose QUIT on already said what went wrong. The same after a start
// that has told the player itself (OnInit: the box of a native renderer that could not start, the offer after two unfinished starts).
void LarecompApp::ReportError(std::string_view message) {
  if (boot_build_ended_by_player_.load(std::memory_order_acquire) || start_told_player_.load(std::memory_order_acquire)) {
    rex::app::App::ReportError(message);
    return;
  }
  TitleApp::ReportError(message);
}

// The boot work behind the progress popup: first the shader packs, when the renderer has none (LARecomp builds them from
// the player's own game files, both formats), then the mods and the music. It runs off the UI thread with the popup
// drawing: this loop pumps RunFrame (OnTitleLaunch is on the UI thread) until it is done. A shader build that fails or is
// cancelled ends in a dialog and the guest does not start; Retry runs it again.
// CHECK: RunFrame from inside OnTitleLaunch (nested pump) is allowed: the phase is kTitleLaunch, the UI thread is this one.
bool LarecompApp::RunBootBuild(rex::kernel::TitleRuntime& title) {
  bool force = false;
  for (;;) {
    auto shaders = std::make_shared<larecomp::shaderbuild::Phase>(GetTitleRuntime().GetTitlePaths().game_root.Get(),
                                                                   title.GetMembase().GetBase(), force);
    std::atomic<bool> finished{false};
    larecomp::StartBootBuildWithOverlay(
        GetUI(),  // CHECK (L5): the popup is an IDialog added to IUISystem
        [shaders]() {
          shaders->Run();
          if (shaders->Ok()) mc::modloader::Init();
        },
        [&finished]() { finished = true; });
    while (!finished) {
      if (!RunFrame()) {
        larecomp::RequestBootBuildCancel();
        larecomp::WaitForBootBuild();
        return false;
      }
    }
    if (shaders->Finish()) {
      normal_renderer_failed_ = false;
      break;
    }
    // Closing the game after a build that failed is no way out of the try: the normal renderer did not start.
    if (!shaders->Cancelled()) normal_renderer_failed_ = true;
    bool retry = false, decided = false;
    // A third way out for a build that failed (not for one the player stopped): the compatibility renderer, which needs no shader packs.
    // It ends this start like QUIT does (retry stays false), after it set the choice and started the game again.
    std::function<void()> compatibility;
#if !defined(__APPLE__)
    if (!LaunchSetsRendererDriver()) {
      compatibility = [&] {
        SwitchToCompatibilityRenderer();
        decided = true;
      };
    }
#endif
    shaders->ShowFailure(GetUI(), [&](bool f) { force = f; retry = true; decided = true; }, [&] { decided = true; },
                         std::move(compatibility));
    while (!decided) {
      if (!RunFrame()) return false;
    }
    if (!retry) return false;
  }

  larecomp::damaged::Install(GetUI(), GetTitleRuntime().GetTitlePaths().game_root.Get());

  if (ls::mcla_renderer_notice_preview.Get()) {
    larecomp::ShowRendererNotice(GetUI(), true, [](bool) {});  // over the running game, so that a take can picture it
  }

  LARECOMP_Discord_Init();
  InitPauseMenuHooks();
  larecomp::StartOnlineToast(GetUI());
  mcla::ui::StartModFileToasts(GetUI());  // after the boot build: the mod files it refused
  mcla::ui::StartSaveNotice(GetUI());
  larecomp::StartServerBrowser(GetUI(), &GetInput());
  larecomp::StartIdentity(GetUI());
  larecomp::StartFriendsWindow(GetUI());
  larecomp::vote_kick::StartVoteKick(GetUI());
  larecomp::StartVehicleRename(GetUI());
  larecomp::StartWheelSetupWindow(GetUI());
  InitMapMouse();
  InitStringTableTools();
  InitHooks();  // its own modloader::Init call is a no-op after the build
  return true;
}

// -----------------------------------------------------------------------------------------------------------------
// The hidden fallback to the XENIA renderer (gpu/renderer_fallback.h): the compatibility renderer.

// The compatibility renderer on a PC with neither Direct3D 12 nor Vulkan stops inside the SDK's start, which ends as a crash
// report. Asked here, before the SDK makes it: one box that says why, and the game closes normally. The native renderer asks
// the same at its own refusal (renderer.cpp Startup).
void LarecompApp::EndIfNoGraphics() const {
#if defined(LARECOMP_HAS_GPU) && !defined(__APPLE__)
  namespace support = mcla::gpu::support;
  const auto choice = mcla::gpu::RendererChoiceOf(larecomp::cvar::GetFlagByName("gpu.driver"));
  if (batch_ != BatchMode::kNone || choice == mcla::gpu::RendererChoice::kLarecomp ||
      choice == mcla::gpu::RendererChoice::kNotSet) {
    return;
  }
  const support::Facts facts = support::Probe();
  if (!support::NothingCanRunTheGame(facts)) return;
  const std::string text = support::NoGraphicsText(facts.card);
  LARECOMP_APP_ERROR("[renderer] {}", text);
  if (rex::platform::GetEnvironmentValue(larecomp::crash::kNoDialogEnv).value_or(std::string()).empty()) {
    rex::ShowMessageBox(rex::MessageType::kError, text);
  }
  larecomp::exitfast::RunFlushes();
  larecomp::exitfast::RunNote();
  larecomp::exitfast::EndNow(0);
#endif
}

// True when a command line option or an environment variable sets gpu.driver: they beat larecomp.toml, and a restart keeps the command
// line, so a saved choice could not win (renderer_fallback.h WayFor).
bool LarecompApp::LaunchSetsRendererDriver() const {
  const larecomp::cvar::Source source = larecomp::cvar::GetFlagSource("gpu.driver");
  return source == larecomp::cvar::Source::kCommandLine || source == larecomp::cvar::Source::kEnvironment;
}

// Writes gpu.driver for the compatibility renderer into larecomp.toml and starts the game again (the new game waits for this one to end:
// restart.h). True when the new game is on its way; the caller ends this one. When the file cannot be written, or the new game cannot be
// started, the player gets a box that says what to do by hand, and this returns false.
// CHECK: from OnInit and from the boot build's failure dialog (both on the UI thread, the window open); the new process waits up to 30 s for
// this one to be gone, and this one ends through the SDK's failed-start path.
bool LarecompApp::SwitchToCompatibilityRenderer() {
#if defined(__APPLE__)
  LARECOMP_APP_ERROR("[renderer] the compatibility renderer is unavailable on macOS");
  return false;
#else
  namespace fb = mcla::gpu::fallback;
#if defined(_WIN32)
  constexpr bool kWindows = true;
#else
  constexpr bool kWindows = false;
#endif
  const std::filesystem::path config = ConfigFilePath();
  // A try that is refused goes back to the player's own choice, not to this platform's.
  std::string driver = trying_normal_renderer_ ? mcla::gpu::retry::TriedDriver(config) : std::string();
  if (driver.empty()) driver = mcla::gpu::FallbackDriver(kWindows);
  const fb::DriverEdit edit = fb::EditFor(driver);
  const bool written = !config.empty() && larecomp::profiles::EditConfig(config, {{edit.key, edit.value, false}});
  if (!written) {
    LARECOMP_APP_ERROR("[renderer] could not write {} to {}: the compatibility renderer is not set", fb::ConfigLine(driver),
                       larecomp::profiles::Utf8FromPath(config));
    GetUI().ShowMessage(rex::MessageType::kError, "LARecomp", fb::ManualText(driver, false));
    return false;
  }
  mcla::gpu::retry::Stayed(config, driver, larecomp::kBuildCommit);
  LARECOMP_APP_INFO("[renderer] the compatibility renderer is set ({} in {}); starting the game again", fb::ConfigLine(driver),
                    larecomp::profiles::Utf8FromPath(config));
  if (!mcla::RelaunchGame()) {
    LARECOMP_APP_ERROR("[renderer] the compatibility renderer is set, but the game could not be started again");
    GetUI().ShowMessage(rex::MessageType::kError, "LARecomp", fb::ManualText(driver, true));
    return false;
  }
  return true;
#endif
}

// After two starts in a row that never got going: the box that offers the compatibility renderer (the first button, the default) or "keep
// trying". Arms the watch for this start first. True when the player took the offer and the game is on its way again: OnInit then ends this
// start. Not asked when the launch sets gpu.driver itself (the offer could not win). CHECK: the first start after two crashes at start.
bool LarecompApp::OfferCompatibilityRendererAfterCrashes() {
  namespace fb = mcla::gpu::fallback;
  const std::filesystem::path start_file = LarecompLogFolder() / std::string(fb::kStartFileName);
  if (trying_normal_renderer_) {
    fb::Watch().OnPresented([config = ConfigFilePath(), log = session_log_] {
      mcla::gpu::retry::Presented(config, log);
      LARECOMP_APP_INFO("[renderer] the normal renderer has drawn its pictures; a normal close settles the try");
    });
  }
  // A second copy started while the first is still preparing is not a start that failed. The marker is the operating system's and goes away
  // with its process, however that ends, so a crash cannot leave the count switched off.
  const bool other_copy = larecomp::marker::OtherRunning();
  if (other_copy && !trying_normal_renderer_) {
    LARECOMP_APP_INFO("[renderer] another copy of the game is running: this start is not counted");
  }
  const int unfinished = fb::Watch().ArmStart(start_file, other_copy, trying_normal_renderer_);
  if (unfinished > 0) {
    LARECOMP_APP_WARN("[renderer] {} start(s) of the native renderer before this one never finished ({})", unfinished,
                      larecomp::profiles::Utf8FromPath(start_file));
  }
  if (!fb::OfferAfter(unfinished) || LaunchSetsRendererDriver()) {
    return false;
  }
  LARECOMP_APP_WARN("[renderer] the last {} starts of the native renderer never finished; offering the compatibility renderer", unfinished);
  // The first button is the default (Enter), the last the escape (Esc, the X). Windows: LARecomp's own box (gpu/choice_box.h), which sizes
  // each button from its label and puts the action first; the SDK's box cut the long label and put it last.
  std::optional<int> answer;
#if defined(LARECOMP_HAS_GPU)
  fb::TwoButtonBox own;
  own.icon = fb::BoxIcon::kWarning;
  own.title = "LARecomp";
  own.body = fb::UnfinishedStartsText(unfinished);
  own.action = std::string(fb::kButtonText);
  own.way_out = std::string(fb::kKeepTryingText);
  LARECOMP_APP_WARN("{}: {}", own.title, own.body);
  answer = fb::ShowTwoButtonBox(own);
  if (answer) {
    LARECOMP_APP_INFO("[renderer] the box with the compatibility renderer button: {}", *answer == 0 ? own.action : own.way_out);
  }
#endif
  if (!answer) {  // no box of ours (not Windows, no GPU part in this build, or it could not be built): the SDK's
    rex::ui::ChoiceConfig box;
    box.type = rex::MessageType::kWarning;
    box.title = "LARecomp";
    box.body = fb::UnfinishedStartsText(unfinished);
    box.buttons = {std::string(fb::kButtonText), std::string(fb::kKeepTryingText)};
    if (const auto sdk_answer = GetUI().ShowChoice(box)) {
      answer = static_cast<int>(*sdk_answer);
    }
  }
  if (answer && *answer == 0) {
    fb::Watch().Finish();  // not a crash of this start: the file goes
    if (SwitchToCompatibilityRenderer()) {
      start_told_player_.store(true, std::memory_order_release);
      return true;
    }
    return false;  // the box said what to do by hand: the native renderer is tried again, uncounted
  }
  fb::Watch().CountAgain();
  return false;
}

// -----------------------------------------------------------------------------------------------------------------
// The way back from the compatibility renderer.

std::filesystem::path LarecompApp::ConfigFilePath() const {
  return settings_config_path_.empty() ? rex::GetPathSettings().config_file.Get() : settings_config_path_;
}

void LarecompApp::TryNormalRendererAfterUpdate(const std::filesystem::path& config) {
  namespace retry = mcla::gpu::retry;
#if defined(LARECOMP_HAS_GPU) && !defined(__APPLE__)
  if (config.empty()) return;
  const bool launch_sets = larecomp::cli::LastValueOf(cli_options_, "gpu.driver").has_value() ||
                           !rex::platform::GetEnvironmentValue("REX_GPU_DRIVER").value_or(std::string()).empty();
  // A restarted game has waited for the one it replaces by now (the constructor), so another copy here is one the player started.
  const bool another_copy = larecomp::marker::OtherRunning();
  if (another_copy) {
    LARECOMP_APP_WARN("[renderer] another copy of the game is running: the renderer choice is left as it is");
  }
  const retry::Outcome outcome = retry::AtStart(config, larecomp::kBuildCommit, launch_sets, another_copy, ls::FileCompatibilityDriver);
  trying_normal_renderer_ = !launch_sets && !another_copy && outcome.record.state == retry::State::kTrying;
  if (outcome.failed) {
    LARECOMP_APP_WARN("[renderer] a new build would try the normal renderer, but the files beside larecomp.toml could not be written");
  } else if (outcome.step == retry::Step::kTry) {
    LARECOMP_APP_INFO("[renderer] first start of this build on a PC set to the compatibility renderer ({}): trying the normal renderer once",
                      outcome.record.driver);
  } else if (outcome.step == retry::Step::kGoBack) {
    LARECOMP_APP_WARN("[renderer] the try of the normal renderer failed: back to the compatibility renderer ({}) until the next update",
                      outcome.record.driver);
  } else if (trying_normal_renderer_ && outcome.record.starts == 1) {
    LARECOMP_APP_INFO("[renderer] updated while a try of the normal renderer was under way: trying it for this build");
  } else if (trying_normal_renderer_) {
    LARECOMP_APP_INFO("[renderer] the last start did not show whether the normal renderer works: trying again (start {} of {} for this build)",
                      outcome.record.starts, retry::kStartsPerBuild);
  }
#else
  (void)config;
#endif
}

// At every start on the compatibility renderer, however it was chosen. Only unattended runs (LARECOMP_NO_CRASH_DIALOG, crash_options.h) and
// the batch actions, which never get here, go without it.
bool LarecompApp::ShowRendererNotice() {
#if defined(LARECOMP_HAS_GPU) && !defined(__APPLE__)
  if (mcla::gpu::Enabled() || larecomp::cvar::Query<bool>("headless") || !GetUI().HasWindow() ||
      !rex::platform::GetEnvironmentValue(larecomp::crash::kNoDialogEnv).value_or(std::string()).empty()) {
    return false;
  }
  LARECOMP_APP_WARN("[renderer] running on the compatibility renderer; telling the player");
  larecomp::ShowRendererNotice(GetUI(), !LaunchSetsRendererDriver(), [this](bool back) {
    renderer_notice_answer_ = back ? 1 : 0;
    step_done_ = true;
  });
  return true;
#else
  return false;
#endif
}

// -----------------------------------------------------------------------------------------------------------------
// The title ended by itself (title_exit_rules.h). The game is started again as a new process, the way RESTART GAME does it: it keeps
// the whole command line and works under the launcher, from an AppImage and on the Mac. The SDK's own answers are not used: its
// restart passes on only the SDK's options, and its "Restart" button loads the title a second time in this process, which this app
// has never done. The launch data the game left is already on disk; the next boot reads it.
void LarecompApp::OnTitleExit(rex::kernel::TitleExitReason reason) {
  namespace te = larecomp::titleexit;
  rex::ui::IUISystem& ui = GetUI();
  const bool asked = reason == rex::kernel::TitleExitReason::kRelaunch;
  const te::Action action = te::Decide(asked, rex::app::IsShutdownRequested(), ui.HasWindow(), restarted_by_game_);
  LARECOMP_APP_INFO("[title] the game ended by itself (reason {}), restarted by it before: {}", static_cast<int>(reason),
                    restarted_by_game_);
  // No more frames come from a game that has ended: a prompt waiting for the player is not a freeze.
  if (action != te::Action::kClose) StopFreezeWatchdog();
  const auto tell_and_close = [&ui](const char* text) {
    if (!ui.HasWindow()) {
      rex::app::RequestShutdown(1);
      return;
    }
    ui.ShowPrompt({.title = "LARecomp", .body = text, .buttons = {"OK"}},
                  [](const rex::ui::PromptResult&) { rex::app::RequestShutdown(1); });
  };
  const auto restart = [&ui, tell_and_close](bool by_game) {
    mcla::RequestGameRestart(
        ui, [tell_and_close] { tell_and_close("The game could not be started again. Start it again yourself."); }, by_game);
  };
  switch (action) {
    case te::Action::kRestart:
      restart(true);
      break;
    case te::Action::kRefuse:
      LARECOMP_APP_ERROR("[title] the game asked to start again twice in a row: not starting it again");
      tell_and_close(
          "The game asked to restart again right after restarting, so it was not restarted. Start it again yourself. If this keeps "
          "happening, remove the add-on or mod content you installed last.");
      break;
    case te::Action::kAsk:
      ui.ShowPrompt({.title = "LARecomp", .body = "The game has closed by itself.", .buttons = {"Restart", "Exit"}},
                    [restart](const rex::ui::PromptResult& result) {
                      if (result.canceled) return;
                      if (result.button == 0) {
                        restart(false);
                      } else {
                        rex::app::RequestShutdown(0);
                      }
                    });
      break;
    case te::Action::kClose:
      TitleApp::OnTitleExit(reason);
      break;
  }
}

// A normal window close: SDL's close event reaches the listeners first (here), then the SDK's close handler asks for a
// shutdown (RequestShutdown(0)), the main loop ends and App::Shutdown stops the title (TitleApp::OnStop) and calls OnShutdown.
// The save wait must come BEFORE the title is terminated, so it runs from the event, on the UI thread, before the
// shutdown request. Read from sdl3_ui_driver.cpp (2026-11-18): kClose (SDL_EVENT_WINDOW_CLOSE_REQUESTED and SDL_EVENT_QUIT) is
// delivered by State::Process from WaitEvents, i.e. from the frame loop (RunFrame) on the UI thread. The event WATCH (WatchEvent)
// delivers only kResize and kExposed, and only inside the Windows modal move/size loop, so the 0.10 deadlock (the close ran
// inside a watcher with the mouse-capture mutex held) cannot happen on kClose.
void LarecompApp::OnUIEvent(const rex::ui::UIEvent& event) {
  using Type = rex::ui::UIEvent::Type;
  larecomp::uievents::DispatchWindow(event);  // the handlers of the input state and the keyboard
  switch (event.GetType()) {
    case Type::kClose:
      FinishWindowCloseWork();
      break;
    case Type::kResize:
      PublishWindowSize(GetUI());
#if defined(LARECOMP_HAS_GPU)
      mcla::gpu::RequestResize(mcla::gpu::ResizeSource::kWindowEvent);
#endif
      break;
    case Type::kFocus:
      // The event carries no direction and IsFocused() still has the old value while the listeners run (UISystem::State::OnEvent
      // tells them first, then updates its flag), so the answer is read a moment later, on the same thread.
      GetUI().PostTask([this] {
        const bool focused = GetUI().IsFocused();
        mcla::display::OnFocusChanged(focused);  // FULLSCREEN (exclusive) gives the display its mode back
        VibrationFocus(focused);  // motors off in the background, the game's last level on return
        larecomp::uievents::DispatchFocus(focused);
      });
      break;
    default:
      break;
  }
}

// The UI system hands every key, mouse and wheel event that no overlay holds to its listeners, in order, on the UI thread, before it
// runs its own binds (so a handler skips a key a bind owns: ui/overlay_support.h IsBoundKey).
void LarecompApp::OnInputEvent(rex::InputEvent& event) { larecomp::uievents::DispatchInput(event); }

// The close watchdog's two lines (EndAfterHang runs them on its helper thread). The first keeps the words the checkers read ("still running N s",
// N = 5 unless the watchdog waited for the renderer's driver calls, close_watchdog.h) and says where the renderer's shutdown was. What the
// watcher saw is left here for it: the watcher logs nothing itself (a log line may need a lock the hung thread holds).
static std::atomic<long long> g_watchdog_elapsed_ms{0};
static std::atomic<bool> g_watchdog_renderer_started{false};
static std::atomic<bool> g_watchdog_renderer_finished{false};
static std::atomic<const char*> g_watchdog_renderer_stage{nullptr};
static std::atomic<bool> g_watchdog_renderer_driver_call{false};
static std::atomic<long long> g_watchdog_renderer_quiet_ms{0};
// Where the close was, from close_phases.h (set by the steps of the close, read here without waiting for the closing thread), and the watcher's own thread id, which
// the thread report does not suspend.
static std::atomic<uint32_t> g_watchdog_watcher_thread{0};
// The hidden setting mcla_hang_close_at stops the close on purpose at one step (close_phases.h BlockAt): this parks the closing thread there until the watchdog ends the
// process. A named function that is never inlined, so the thread report's frame for the blocked thread points at it.
[[gnu::noinline]] static void BlockTheCloseOnPurpose(larecomp::closephase::Phase phase) {
  LARECOMP_APP_WARN("[quit] mcla_hang_close_at: the close stops here on purpose ('{}'); the close watchdog ends the game", larecomp::closephase::Name(phase));
  for (;;) std::this_thread::sleep_for(std::chrono::hours(1));
}
// The close reached a step: the phase moves forward (the watchdog's report names it) and, when the hidden setting names this step, the close stops here.
static void EnterClosePhase(larecomp::closephase::Phase phase) { larecomp::closephase::Enter(phase, &BlockTheCloseOnPurpose); }
// The log's end of the thread report: one error line each, under one tag.
class HangReportLog final : public larecomp::hangreport::Sink {
 public:
  void Line(const char* text) override { LARECOMP_APP_ERROR("[quit] hang report: {}", text); }
};
static void WatchdogSaysSo() {
  larecomp::closewatch::RendererState renderer;
  renderer.started = g_watchdog_renderer_started.load(std::memory_order_acquire);
  renderer.finished = g_watchdog_renderer_finished.load(std::memory_order_relaxed);
  renderer.stage = g_watchdog_renderer_stage.load(std::memory_order_relaxed);
  renderer.in_driver_call = g_watchdog_renderer_driver_call.load(std::memory_order_relaxed);
  renderer.quiet_ms = g_watchdog_renderer_quiet_ms.load(std::memory_order_relaxed);
  const std::string text = larecomp::closewatch::EndText(g_watchdog_elapsed_ms.load(std::memory_order_relaxed), renderer);
  LARECOMP_APP_ERROR("[quit] {}", text);
  const larecomp::closephase::Info& phase = larecomp::closephase::Describe(larecomp::closephase::Current());
  LARECOMP_APP_ERROR("[quit] post-render close phase: {} (step {} of {}); what runs in it: {}", phase.name, static_cast<int>(phase.phase) + 1,
                     static_cast<int>(larecomp::closephase::kPhaseCount), phase.inside);
  // Then which thread was where. This hook runs on a thread of EndAfterHang's own for it, never on the watcher: a report that throws, faults or gets stuck costs
  // the flush hooks nothing (they run after kReportWaitMs at the latest), and the process ends after kEndWaitMs whatever it is doing.
  larecomp::hangreport::Options options;
  options.budget_ms = larecomp::closewatch::kReportBudgetMs;
  options.capture_ms = larecomp::closewatch::kReportCaptureMs;
  options.main_tid = g_main_thread_id.load(std::memory_order_acquire);
  options.watcher_tid = g_watchdog_watcher_thread.load(std::memory_order_acquire);
  // The helper that waits for this report and then runs the flush hooks, and the rescue's thread (which may start after the list of threads is made): never suspended.
  options.helper_tid = larecomp::exitfast::HelperThreadId();
  options.is_close_thread = &larecomp::exitfast::IsCloseThread;
  HangReportLog sink;
  larecomp::hangreport::RunInThisProcess(options, sink);
}
// The report did not finish in its time (it is stuck): lets go of the thread it left suspended and says so. Runs on a thread of its own, bounded by exit_fast.h kRescueWaitMs.
static void WatchdogRescue() {
  const larecomp::hangreport::RescueResult rescue = larecomp::hangreport::RescueSuspendedThread();
  switch (rescue.what) {
    case larecomp::hangreport::Rescue::kNothingSuspended:
      LARECOMP_APP_ERROR("[quit] hang report: still running after {} ms; no thread was left suspended", larecomp::closewatch::kReportWaitMs);
      break;
    case larecomp::hangreport::Rescue::kResumed:
      LARECOMP_APP_ERROR("[quit] hang report: still running after {} ms; resumed thread {}, which it had suspended{}", larecomp::closewatch::kReportWaitMs, rescue.tid,
                         rescue.suspended_before > 0 ? " (something else had suspended it too: that stays)" : "");
      break;
    case larecomp::hangreport::Rescue::kResumeFailed:
      LARECOMP_APP_ERROR("[quit] hang report: still running after {} ms; resuming thread {} threw or faulted: it may stay suspended", larecomp::closewatch::kReportWaitMs, rescue.tid);
      break;
  }
}
static void WatchdogDone(const larecomp::exitfast::Report& report) {
  if (report.before_skipped) LARECOMP_APP_ERROR("[quit] hang report: skipped, its thread could not be started (it never runs on the thread that runs the flush hooks)");
  LARECOMP_APP_ERROR("[quit] close watchdog: {} flush hook(s) ran in {} ms{}; the process ends with code {} (a hung shutdown, not a normal exit)", report.ran,
                     report.ms, report.threw > 0 ? ", some threw" : "", larecomp::exitfast::kWatchdogExitCode);
  if (auto* logger = rex::AppInterfaces::Get<rex::ILogger>()) logger->Flush();
}

// What the close needs before the title ends: shader build told to stop, saves finished, devices released. Latched: the event can come
// twice, and StopBeforeTitleEnds does it again for a shutdown that did not come from the window. The renderer is NOT stopped here (0.10 did): this
// runs inside the delivery of the close event, on the UI thread, and the renderer stops with the UI loop still served (StopBeforeTitleEnds).
void LarecompApp::FinishWindowCloseWork() {
  if (close_work_started_.exchange(true, std::memory_order_acq_rel)) return;
  // CHECK: a slow close with either GPU teardown setting should have no frame watchdog report.
  StopFreezeWatchdog();
  larecomp::RequestBootBuildCancel();
  const auto started = std::chrono::steady_clock::now();
  StopVibration();  // first: the waits below take seconds
  PauseMenuSavePendingSettings();  // a pause-menu change that the close interrupted (the QUIT and RESTART routes wrote it already: nothing happens)
  MclaWaitForSaves();  // a career save in flight finishes (10 s limit inside)
  LogAudioDropoutSummary();
  // A take that runs: its frame gate lets the game thread go (the renderer that reads the frames back stops next, and a frame still in flight would never
  // arrive: the game thread would wait out the gate's 20 s in a host wait the SDK's stop cannot end, and the close watchdog would end the process with its hang
  // status: VERIFY-EXIT V02), and its sound lets go of the audio worker's callback and of the device before the SDK stops the worker.
  mc::cinematic::CaptureCloseNow();
  larecomp::triggers::Shutdown();  // the DualSense's triggers back to slack
  larecomp::devwatch::Stop();
  larecomp::impulse::Shutdown();   // the Xbox triggers back to still
  // The wheel's force effects stopped and its device released, by the wheel thread that owns them; bounded, a thread stuck in a device call is left alone.
  if (!larecomp::wheel::ffb::StopForExit(250)) LARECOMP_APP_WARN("[quit] the wheel's force feedback did not answer within 250 ms: left as it is");
  mcla::display::Shutdown();       // the display's own mode back after FULLSCREEN
  LARECOMP_APP_INFO("[quit] LARecomp's shutdown took {} ms",
                    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count());
  // A bound for whatever the SDK's close still does: armed after the save wait and the renderer stop, which have their own
  // limits. CHECK: App::Shutdown has its own terminate timeout (runtime.terminate_timeout_ms) and ends the process
  // normally; this watchdog only covers a hang.
  // It asks whether the close has made progress, not whether 5 s have passed (close_watchdog.h, VK-SLOW-CLOSE): the renderer's final teardown is
  // calls into the graphics driver that took up to 4.7 s with another game running, so a close that is moving, or is inside such a call, is waited for
  // (8 s for a driver call, 12 s at the most); a close that is stuck anywhere else ends after 5 s as before.
  const auto armed = std::chrono::steady_clock::now();
  // The proof that the report names a stuck step: the close is made to stop at the step the hidden setting names (close_phases.h), once, and the watchdog below
  // ends the game. Read here, while the settings still work (OnShutdown unregisters them).
  larecomp::closephase::Phase block_at = larecomp::closephase::Phase::kCount;
  if (larecomp::closephase::FromKey(ls::mcla_hang_close_at.Get(), &block_at)) {
    larecomp::closephase::BlockAt(block_at);
    LARECOMP_APP_WARN("[quit] mcla_hang_close_at: the close will stop on purpose at '{}'", larecomp::closephase::Name(block_at));
  }
  std::thread([armed]() {
    g_watchdog_watcher_thread.store(larecomp::hangreport::CurrentThreadId(), std::memory_order_release);
    for (;;) {
      std::this_thread::sleep_for(std::chrono::milliseconds(larecomp::closewatch::kPollMs));
      const long long elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - armed).count();
      bool started = false, finished = false, driver_call = false;
      const char* stage = nullptr;
      long long quiet_ms = 0;
#if defined(LARECOMP_HAS_GPU)
      const mcla::gpu::ShutdownProgress progress = mcla::gpu::ReadShutdownProgress();  // lock-free
      started = progress.started;
      finished = progress.finished;
      driver_call = progress.driver_call;
      stage = progress.stage;
      quiet_ms = progress.quiet_ms;
#endif
      if (!larecomp::closewatch::ShouldEnd(larecomp::closewatch::MakeLook(elapsed_ms, started, quiet_ms, driver_call))) continue;
      g_watchdog_elapsed_ms.store(elapsed_ms, std::memory_order_relaxed);
      g_watchdog_renderer_finished.store(finished, std::memory_order_relaxed);
      g_watchdog_renderer_stage.store(stage, std::memory_order_relaxed);
      g_watchdog_renderer_driver_call.store(driver_call, std::memory_order_relaxed);
      g_watchdog_renderer_quiet_ms.store(quiet_ms, std::memory_order_relaxed);
      g_watchdog_renderer_started.store(started, std::memory_order_release);
      break;
    }
    // Something hung, possibly holding a lock that a log line or a flush hook needs: EndAfterHang runs the log lines and the thread report (hang_report.h), the hooks
    // that have not run and the log's flush on a helper thread and waits for it at most kEndWaitMs (close_watchdog.h: the report's budget and a second for the hooks;
    // exit_fast.h), then ends the process with a status of its own (not 0: the hang was hidden behind a normal exit code). EndProcessNow inside: not std::_Exit,
    // process_exit.h says why (the 2026-11-18 Vulkan crash at exit).
    static_assert(larecomp::closewatch::kReportWaitMs + larecomp::exitfast::detail::kRescueWaitMs + 1000 <= larecomp::closewatch::kEndWaitMs,
                  "the report's wait and the rescue leave the hooks and the flush a second");
    larecomp::exitfast::EndAfterHang(larecomp::exitfast::kWatchdogExitCode, larecomp::closewatch::kEndWaitMs, &WatchdogSaysSo, &WatchdogDone,
                                     larecomp::closewatch::kReportWaitMs, &WatchdogRescue);
  }).detach();
}

// What LARecomp must do before the guest ends: the close work (for a shutdown that did not come from the window: the pause menu's QUIT,
// a restart, a setup failure), the release of the achievement manager, then the renderer. The render thread never waits for the UI
// thread (overlay.h: it posts a pass and takes the last frame), so joining it here cannot deadlock against a pass that never runs. It
// stops BEFORE the title unloads: it reads the guest's memory and the GPU state the title owns. Latched (OnRun's end and OnShutdown
// both call it).
void LarecompApp::StopBeforeTitleEnds([[maybe_unused]] bool ran_title) {
  if (before_title_end_done_.exchange(true, std::memory_order_acq_rel)) return;
  mcla::gpu::fallback::Watch().Finish();  // the game closes by itself: that start did not crash (renderer_fallback.h StartWatch)
  larecomp::archive::StopReadAhead();
  FinishWindowCloseWork();
  // Use one snapshot for the renderer's decision and FinishProcess, while settings still work.
  larecomp::exitfast::Arm(ls::mcla_fast_exit.Get());
  mcla::ui::SetAchievementManager(nullptr);  // the manager goes with the title
  EnterClosePhase(larecomp::closephase::Phase::kRendererStop);
#if defined(LARECOMP_HAS_GPU)
  if (mcla::gpu::Shutdown(ran_title && larecomp::exitfast::Armed())) {
    // The retained renderer still owns its workers and their driver objects.
    larecomp::exitfast::Arm(true);
  }
  // Last, so that a close that hangs before here counts as a hang. A failed start never gets here (OnShutdown needs OnInit).
  if (trying_normal_renderer_ && !normal_renderer_failed_ && !mcla::gpu::DeviceWasLost() &&
      mcla::gpu::retry::Closed(ConfigFilePath()) == mcla::gpu::retry::State::kClosed) {
    LARECOMP_APP_INFO("[renderer] closed before the try of the normal renderer got going: the next start tries again");
  }
#endif
}

// App::Shutdown calls OnStop right after IUISystem BeginStop, so the pre-stop work (the renderer's stop and the latched work) is done at the end of the run, not in
// OnStop (which below only names its start and end for the close watchdog's report): Run() returns on every path that ends the title (the window's close, the
// pause menu's QUIT, a restart, the guest's own exit) and main calls Shutdown at once. A path that never reaches Run (Init or LaunchTitle
// failed, a batch action) takes the latch in OnShutdown, after the title stopped.
// CHECK: DrawOverlays is still served here (BeginStop comes later in Shutdown): the renderer's last overlay passes may post to a UI
// thread that no longer runs frames; the 0.10 order stopped the renderer after BeginStop. Run a quit from the pause menu and from the
// window's close and look for a hang at exit (the 5 s watchdog in FinishWindowCloseWork would end the process with a log line).
void LarecompApp::OnRun() {
  NoteMainThread();
  // MF: follow TitleApp's UI pump and check published facts on the same thread.
  if (!rex::app::IsShutdownRequested()) {
    const auto paths = CurrentPaths();
    machine_facts_.Tick(&paths);
    bool minimize_test_started = false;
    bool minimize_test_restored = false;
    std::chrono::steady_clock::time_point minimize_test_at;
    while (RunFrame()) {
      if (ls::frame_cap_minimize_test.Get() == 2 && !minimize_test_restored) {
        const auto window = GetUI().GetNativeWindow();
        if (window && window->sdl) {
          auto* sdl = static_cast<SDL_Window*>(window->sdl);
          const auto now = std::chrono::steady_clock::now();
          const auto clock_us = std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
          if (!minimize_test_started) {
            minimize_test_started = true;
            minimize_test_at = now;
            LARECOMP_APP_INFO("[frame-cap test] minimize clock_us={} success={}", clock_us, SDL_MinimizeWindow(sdl));
          } else if (now - minimize_test_at >= std::chrono::seconds(5)) {
            minimize_test_restored = true;
            LARECOMP_APP_INFO("[frame-cap test] restore clock_us={} success={}", clock_us, SDL_RestoreWindow(sdl));
          }
        }
      }
#if defined(LARECOMP_HAS_GPU) && defined(__linux__)
      const auto window = GetUI().GetNativeWindow();
      mcla::gpu::SetFrameGenerationWindowHidden(window && window->sdl &&
          (SDL_GetWindowFlags(static_cast<SDL_Window*>(window->sdl)) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)));
#endif
      machine_facts_.Tick();
      if (title_ && title_->IsLoaded()) larecomp::title_memory::Tick(*title_);
    }
  }
  StopBeforeTitleEnds(true);
  EnterClosePhase(larecomp::closephase::Phase::kRunEnded);
}

// The SDK's stop of the title (TitleApp::OnStop: the frame loop, the terminate notifications, the guest threads, the title's threads, then OnTitleUnload and the
// detach of the systems), named before and after for the close watchdog's report. None of its steps has a callback of ours except OnTitleUnload below.
void LarecompApp::OnStop() {
  EnterClosePhase(larecomp::closephase::Phase::kStopEntered);
  TitleApp::OnStop();
  EnterClosePhase(larecomp::closephase::Phase::kStopReturned);
}

// Between the title's threads stopping and the systems' detach (SDK title_state.cpp): the guest threads and the title's threads are gone when this runs.
void LarecompApp::OnTitleUnload(rex::kernel::TitleRuntime& title) {
  // The SDK calls this for every title unload, not only the one of a close (the in-process restart and a failed launch unload the title too): the phase moves only
  // when the close has entered OnStop (close_phases.h EnterTitleUnload).
  larecomp::closephase::EnterTitleUnload(&BlockTheCloseOnPurpose);
  TitleApp::OnTitleUnload(title);
}

// After the title stopped, before the drivers shut down (logging and settings still work).
void LarecompApp::OnShutdown() {
  EnterClosePhase(larecomp::closephase::Phase::kShutdownListener);
  g_termination_log_closed.store(true, std::memory_order_release);  // the signal helper thread (InstallTerminationSignals) stops logging
  // The UI system's event guard and the cached interface pointers go before rex::Stop takes the systems away.
  ui_listener_ = {};
  larecomp::sdk::Reset();
  StopBeforeTitleEnds();  // the latched work of OnRun's end, for a path that never ran (restart, setup failure, batch actions)
  EnterClosePhase(larecomp::closephase::Phase::kShutdownBuilds);
  larecomp::RequestBootBuildCancel();
  larecomp::WaitForBootBuild();
  larecomp::citypackbuild::StopBackgroundBuild();  // a background city pack build still running is cancelled between sectors and joined (before the log stops)
  EnterClosePhase(larecomp::closephase::Phase::kShutdownDiscord);
  LARECOMP_Discord_Shutdown();
  mc::profiler::Shutdown();
  EnterClosePhase(larecomp::closephase::Phase::kShutdownTimer);
  mc::DisableHighResTimer();
  EnterClosePhase(larecomp::closephase::Phase::kShutdownSettings);
  detailed_logging_ = {};
  ls::UnregisterAll();
  EnterClosePhase(larecomp::closephase::Phase::kShutdownLog);
  ShutdownLarecompLogging();
  EnterClosePhase(larecomp::closephase::Phase::kShutdownDone);
}

// After OnShutdown, in the SDK's Shutdown: TitleApp's release (COM), then the SDK unregisters the settings, stops its systems and tears down.
void LarecompApp::OnRelease() {
  EnterClosePhase(larecomp::closephase::Phase::kReleaseEntered);
  TitleApp::OnRelease();
  EnterClosePhase(larecomp::closephase::Phase::kReleased);
}

// After Shutdown() returned: the saves are finished, the settings and the log are written, the renderer, the audio and the guest are stopped.
// What the exit used to do next (the C runtime's atexit handlers and static destructors, then the DLL detach of the SDK's libraries) is what a
// guest thread the SDK left running could still meet half destroyed (exit_fast.h has the history: three exit crashes), and nothing in it writes
// anything the process needs, so with mcla_fast_exit on (the default) the process ends here. The exit code is the SDK's.
// CHECK: rex::Shutdown() (App's destructor, which this skips) also logs the settings notices still queued, ends the SDK's profiler (perf.profiler,
// a developer setting) and the log session: a notice that came after the last Init is not logged on this path, the profiler's trace is not finished
// (use mcla_fast_exit=false for a profile); the log itself is flushed (rex::log::Flush in OnShutdown and again in the note hook).
int LarecompApp::FinishProcess(int code) {
  EnterClosePhase(larecomp::closephase::Phase::kFinishFlush);
  const larecomp::exitfast::Report report = larecomp::exitfast::RunFlushes();
  EnterClosePhase(larecomp::closephase::Phase::kFinishExit);
  if (!larecomp::exitfast::Armed()) {
    // The exe's global objects are immortal (settings/immortal.h) whatever the switch says, so the C runtime's exit no longer destroys the
    // writers that finished a file in their destructor (the state log, the free camera's recording): their hooks run in this mode too.
    LARECOMP_APP_INFO("[quit] mcla_fast_exit is off: the process ends through the C runtime's exit ({} flush hook(s) ran in {} ms{}); the exe's global objects are not destroyed in either mode",
                      report.ran, report.ms, report.threw > 0 ? ", some threw" : "");
    larecomp::exitfast::RunNote();  // "Process exiting normally" while the logger still runs (the atexit handler comes after the SDK ended it)
    return code;
  }
  LARECOMP_APP_INFO("[quit] fast exit: the orderly shutdown is done ({} flush hook(s) in {} ms{}); the process ends now with code {}, without the static destructors (mcla_fast_exit)",
                    report.ran, report.ms, report.threw > 0 ? ", some threw" : "", code);
  larecomp::exitfast::EndNow(code);
}

rex::platform::CrashReporterOptions LarecompApp::GetCrashOptions() {
  TakeBackCrashHandlers();  // Windows: our abort and terminate handlers over the runtime's (it has put its own in place by now): they name the frames and end the process
  // This is the first app callback after the SDK applies the file, environment and command line.
  // Earlier log lines use their startup level; the player's detail choice applies here and live.
  detailed_logging_ = BindDetailedLogging(ls::detailed_logs, rex::GetLogger().level);
  // CHECK (L3/L4): LARecomp's own crash handler (crash_handler.cpp: minidump, log of the last hook, Linux signal handlers)
  // and the SDK's reporter both want the process-wide filter; the SDK's is installed first, then InstallCrashLoggerAfterRuntime.
  rex::platform::CrashReporterOptions options = TitleApp::GetCrashOptions();
  options.app_name = std::string(LARECOMP_PRODUCT_NAME " (") + larecomp::kBuildId + ")";
  if (CrashDialogSuppressed()) {
    options.show_dialog = false;
    // Words for the start line: no "crash", "fail" or "error" (in any case), not even in a tag. The test checkers scan the log for those
    // words, case-insensitively, and read any line that holds one as a crash, so every run of a main-based build was marked INVALID.
    LARECOMP_APP_INFO("[reports] the message box is off for this run");
  }
  return options;
}
