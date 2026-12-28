#ifndef REXGLUE_HAS_XEO3_TARGET
// larecomp - ReXGlue Recompiled Project, on rexglue 0.11: a rex::app::TitleApp (larecomp_app.h).
//
// This file is yours to edit. 'rexglue migrate' will NOT overwrite it.

#include "larecomp_app.h"

#include "bootprogress/city_pack_rules.h"
#include "crash_handler.h"
#include "crash_options.h"
#if defined(_WIN32) && defined(LARECOMP_HAS_GPU)
#include "gpu/vulkan_start_guard.h"
#endif
#include "settings/larecomp_settings.h"
#include "settings_ui/action.h"

#include <rex/logging/log_category.h>

#include <cmath>
#include <cstdio>
#include <cstdint>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// Direct3D 12 Agility SDK exports.
// The D3D12 runtime checks these exported symbols in the main executable.
// 619 corresponds to D3D12Core.dll version 1.619.6.0 shipped in assets/D3D12 (every 1.619.x release keeps 619).
extern "C" {
__declspec(dllexport) extern const uint32_t D3D12SDKVersion = 619;
__declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\";
}
#endif

uint8_t* g_guest_mem = nullptr;

extern "C" float roundevenf(float x) {
    return std::nearbyint(x);
}

extern "C" double roundeven(double x) {
    return std::nearbyint(x);
}

// Init, the first-launch wizards (save picker, ISO installer, save import: each draws in the window and is pumped by
// RunSetupFrame), LaunchTitle (the boot build behind the progress popup happens inside it, in OnTitleLaunch), Run,
// Shutdown. REX_TITLE_APP would do Init, LaunchTitle, Run, Shutdown; the wizards need the gap.
static int LarecompMain(LarecompApp& app, const rex::CLIArgList& args) {
    // The actions end the process before any window or runtime exists, so the app has to know before Init (it decides
    // what systems to ask for). The launcher's setup passes both on one command line: the packs first, then the pipelines.
    // The city actions (the launcher's setup, one process each): --build_city_pack builds the city pack for the ray traced shadows, --build_city_hit the hit file and the texture file over it,
    // --check_city_hit checks them; given with another action they run after it, in that order (bootprogress/city_pack_rules.h PlanActions decides what runs first and what follows).
    larecomp::citypackbuild::ActionFlags flags;
    flags.shader_packs = args.Has("build_shader_packs");
    flags.precache = args.Has("precache_pipelines");
    flags.city_pack = args.Has("build_city_pack");
    flags.city_hit = args.Has("build_city_hit");
    flags.check_city_hit = args.Has("check_city_hit");
    const larecomp::citypackbuild::ActionPlan plan = larecomp::citypackbuild::PlanActions(flags);
    using larecomp::citypackbuild::ActionKind;
    switch (plan.first) {
        case ActionKind::kBuildShaderPacks: app.SetBatchMode(LarecompApp::BatchMode::kBuildShaderPacks); break;
        case ActionKind::kPrecachePipelines: app.SetBatchMode(LarecompApp::BatchMode::kPrecachePipelines); break;
        case ActionKind::kBuildCityPack: app.SetBatchMode(LarecompApp::BatchMode::kBuildCityPack); break;
        case ActionKind::kBuildCityHit: app.SetBatchMode(LarecompApp::BatchMode::kBuildCityHit); break;
        case ActionKind::kCheckCityHit: app.SetBatchMode(LarecompApp::BatchMode::kCheckCityHit); break;
        case ActionKind::kNone: break;
    }
    // MF: the machine probe is a standalone action and takes precedence over the build actions.
    if (args.Has(larecomp::cli::kProbeMachineAction)) {
        app.SetBatchMode(LarecompApp::BatchMode::kProbeMachine);
    }
    app.SetAlsoCityActions(plan.then_city_pack, plan.then_city_hit, plan.then_check_city_hit);
    // OnConfigure reads larecomp.toml before the command line is applied: tell it where, when the player says (--config_file).
    if (const auto config = args.Get("config_file"); config && !config->empty()) {
        app.SetConfigFileHint(std::filesystem::path(std::u8string(config->begin(), config->end())));
    }
    // CHECK: both given at once (0.10 ran the packs and then the pipelines in one process): BatchMode needs a third value,
    // or RunBatchMode runs both when both options are present.
    // The SDK stops the start on an option it cannot use, so it gets only its own (the actions, its path flags, the positionals);
    // the setting options wait for OnConfigure, where one that cannot be used becomes a log line (settings/cli_rules.h).
    if (app.Init(app.PrepareCommandLine(args))) {
        if (app.GetBatchMode() == LarecompApp::BatchMode::kNone) {
            while (app.SetupPending() && app.RunSetupFrame()) {
            }
            if (!rex::app::IsShutdownRequested() && app.LaunchTitle()) {
                app.Run();
            }
        }
    }
    // The process ends inside FinishProcess (exit_fast.h) unless mcla_fast_exit is off, in which case this returns the code.
    return LarecompApp::FinishProcess(app.Shutdown());
}

// BS-G: --describe is answered before the title app is constructed.
namespace larecomp {
extern const char kDescribeJson[];  // Generated when CMake writes the install manifest.
}

// GX: catalog collection runs without creating the title app, its window or the game-running marker.
static int ReXTitleEntry(const rex::CLIArgList& args) {
#if defined(_WIN32) && defined(LARECOMP_HAS_GPU)
    if (args.Has(mcla::gpu::vulkan_start::kChildProbeFlag)) {
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        return mcla::gpu::RunVulkanStartProbeChild() ? 0 : 1;
    }
#endif
    ConfigureWindowlessCrashPolicy(larecomp::crash::HasWindowlessAction(
        [&args](std::string_view name) { return args.Has(name); }));
    if (args.Has("describe")) {
        return std::fputs(larecomp::kDescribeJson, stdout) >= 0 && std::fflush(stdout) == 0 ? 0 : 1;
    }
    constexpr auto dump_flag = larecomp::cli::kDumpSettingsUi;
    if (args.Has(dump_flag)) return larecomp::settings_ui::DumpSettingsUi(args.Get(dump_flag));
    if (!args.Has("build_shader_packs") && !args.Has("precache_pipelines") && !args.Has("build_city_pack") &&
        !args.Has("build_city_hit") && !args.Has("check_city_hit")) {
        larecomp::settings_ui::RefreshSettingsUi();
    }
    LarecompApp app;
    // The SDK prints an exception that escapes to stderr, which a windowed game does not have, and ends with code 1.
    // Say it in the log first (an error line is written at once).
    try {
        return LarecompMain(app, args);
    } catch (const std::exception& error) {
        REXLOG_ERROR("[start] the game stops on an error: {}", error.what());
        throw;
    } catch (...) {
        REXLOG_ERROR("[start] the game stops on an unknown error");
        throw;
    }
}

REX_DETAIL_ENTRY_POINTS(ReXTitleEntry)
#endif // REXGLUE_HAS_XEO3_TARGET
