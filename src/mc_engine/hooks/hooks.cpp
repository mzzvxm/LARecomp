// Entry points of the hook layer. InitHooks() runs once at startup, before any
// guest code, and Patch_DeltaTimePre() is the per-frame tick the features hang
// off. The hooks themselves live in the other files of this folder, one per
// category; what they share is in hooks_internal.h.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include "mc_engine/online/friends/friends.h"
#include "mc_engine/online/vote_kick/vote_kick.h"
#include "mc_engine/online/car_market/car_market.h"
#include "settings/larecomp_settings.h"
#include <atomic>
#include <string>
#include <string_view>

#include "hooks.h"
#include "hooks_internal.h"
#include "guest_timing.h"
#include "hang_report_os.h"
#include "discord_rpc/discord_rpc.h"
#include "mc_engine/input/adaptive_triggers.h"
#include "mc_engine/input/impulse_triggers.h"
#include "mc_engine/input/input_state.h"
#include "mc_engine/camera/camera_look.h"
#include "mc_engine/camera/camera_trace.h"
#include "../cinematic/cars.h"
#include "../cinematic/director/director.h"
#include "../cinematic/scene_runtime.h"
#include "mc_engine/input/cursor_hide.h"
#include "mc_engine/gameplay/cutscene_gallery.h"
#include "mc_engine/gameplay/hud_units.h"
#include "mc_engine/input/map_mouse.h"
#include "mc_engine/gameplay/map_warp.h"
#include "mc_engine/gameplay/achievement_test.h"
#include "../online/server_browser/browser_join.h"
#include "../modloader/features/mod_breakables.h"
#include "../modloader/features/mod_glows.h"
#include "../modloader/modloader.h"
#include "../mp3custom/mp3custom.h"
#include "../online/race_props.h"
#include "../online/car_guard.h"
#include "car_model_name_guard.h"
#include "../online/stock_physics.h"
#include "../online/online_tables.h"
#include "mc_engine/display/ultrawide.h"

// See hooks.h: the manifest hook at sub_82130678 returns right after this call.
void MCLA_DiscErrorBypass() {}

void InitHooks() {
    InitStreamQueue();
    // Builds xarchive_mods.rpf from models/*.obj. Must run before guest code
    // reaches sub_822C4630 and mounts the archives.
    mc::modloader::Init();

    // Scans <exe>/music and the User Music folder. The tracks are handed to
    // mcMusicManager later, from the ctor hook MCLA_CustomMusic_Install.
    InitCustomMusic();

    // The aspect ratio: the setting and the window's shape (mc_engine/display/ultrawide.h).
    mc::ultrawide::Init();

    ApplyVinylLayerCaps();

    // cam_probe_mark / cam_probe_dump: buttons — snapshot the gameplay camera
    // and diff it, to find what the look-around actually moves. Same
    // flip-back-off shape as the dumps below.
    larecomp::cvar::RegisterChangeCallback("cam_probe_mark",
        [](std::string_view name, std::string_view new_value) {
            if (new_value == "true" || new_value == "1") {
                CameraProbeMark();
                larecomp::cvar::SetFlagByName("cam_probe_mark", "false");
            }
        }
    );

    larecomp::cvar::RegisterChangeCallback("cam_probe_dump",
        [](std::string_view name, std::string_view new_value) {
            if (new_value == "true" || new_value == "1") {
                CameraProbeDump();
                larecomp::cvar::SetFlagByName("cam_probe_dump", "false");
            }
        }
    );

    // The one that is actually usable: arms both samples on a timer, because
    // opening this overlay to press a button is itself enough to take the game
    // out of the camera state being measured.
    larecomp::cvar::RegisterChangeCallback("cam_probe_run",
        [](std::string_view name, std::string_view new_value) {
            if (new_value == "true" || new_value == "1") {
                CameraProbeRun();
                larecomp::cvar::SetFlagByName("cam_probe_run", "false");
            }
        }
    );

    // rubberband_dump: button — writes the 11 parsed tune entries out and flips
    // itself back off so it can be triggered again.
    larecomp::cvar::RegisterChangeCallback("rubberband_dump",
        [](std::string_view name, std::string_view new_value) {
            if (new_value == "true" || new_value == "1") {
                DumpRubberBandTuning();
                larecomp::cvar::SetFlagByName("rubberband_dump", "false");
            }
        }
    );

    // dump_vinyl_shapes: button — toggling ON writes the shape catalog manifest,
    // then flips back OFF so it can be triggered again.
    larecomp::cvar::RegisterChangeCallback("dump_vinyl_shapes",
        [](std::string_view name, std::string_view new_value) {
            if (new_value == "true" || new_value == "1") {
                DumpVinylShapes();
                larecomp::cvar::SetFlagByName("dump_vinyl_shapes", "false");
            }
        }
    );

    // capture_vinyl_shapes: button — starts the hands-free sweep, which runs on
    // the per-frame tick (Patch_DeltaTimePre) and finalizes itself.
    larecomp::cvar::RegisterChangeCallback("capture_vinyl_shapes",
        [](std::string_view name, std::string_view new_value) {
            if (new_value == "true" || new_value == "1") {
                RequestVinylShapeCapture();
                larecomp::cvar::SetFlagByName("capture_vinyl_shapes", "false");
            }
        }
    );

    // Reactivate the game's dev command-line options from <exe>/debug_options.txt.
    // Must run before the game's option consumers (all init/level-load reads).
    ApplyDebugOptions();

    // The MCLA/Performance cvars that map onto those same dev switches. Runs
    // after the file, so a cvar that is on overrides the same name coming from
    // debug_options.txt; a cvar that is off leaves the file's value alone.
    ApplyPerfDebugOptions();

    StartFreezeWatchdog();

    // cam_trace: the renderer reports each present to it.
    mc::camtrace::Install();
}

// Fires at 0x822C22EC, right after the clock update (sub_821BDA90). The delta
// time itself is delivered at the clock source (MCLAFrameDelta /
// MCLAUseRealDelta / MCLAFixedStepPath) rather than overwritten late in the
// frame, which is what caused traffic jitter and physics stutter. What is left
// here is the per-frame housekeeping.
void Patch_DeltaTimePre() {
    const mc::guest_timing::Scope timing(mc::guest_timing::Section::kHousekeeping);
    TickStreamQueue();
    TickVinylReadbackWindow();  // runs every frame regardless of real_frame_delta
    TickGlobalReadback();       // closes the vinyl / photo readback window once both are done
    TickVinylShapeCapture();    // hands-free shape-catalog sweep, if requested
    larecomp::input::Tick();    // active device (controller / keyboard and mouse): attaches the window listener on the first frame
    TickButtonPrompts();        // picks up a live button_prompts change and the controller family in use
    TickCustomMusic();          // custom radio: volume + end-of-track advance
    TickHudUnits();             // hud_speed_units: mph -> km/h, live
    TickCutsceneGallery();      // cutscene replay: close the menu, start the script
    TickMapMouse();             // full map: notices the screen closed, frees the cursor
    TickCursorHide();           // mouse pointer: hidden on pad use or after 3 s still, live
    TickMapWarp();              // warp console command / F9: a mod's warp point <-> back
    larecomp::achievement_test::Tick();  // mcla_test_achievement (debug): one earned achievement through the game's own queue
    larecomp::triggers::Tick(); // DualSense triggers: spring, brake and slip vibration while a car is driven
    larecomp::impulse::Tick();  // Xbox triggers: starts the worker that shakes them on wheelspin and lock-up
    larecomp::browser::TickServerBrowserJoin();  // server browser: drive the picked join
    larecomp::friends::GuestTick();             // friends: what the player is doing
    larecomp::vote_kick::GuestTick();           // votes to kick: leaves the room when told to
    larecomp::car_market::GuestTick();          // cars the players of a room sell each other
    TickModGlows();             // guest scratch for the mods' light glows
    TickModBreakables();        // mods' breakable sector props: knock-over on a hard hit
    TickRaceProps();            // online race props: the watched owner word, if any
    larecomp::stock_physics::Tick();  // a room or a timed event begins or ends: loaded cars change sides
    larecomp::car_guard::Tick();  // rigged-car notice: shows a queued one, restores the dialog text
    mcla::hooks::TickCarModelNameGuard();  // a car model's name pointer written over: reported and put back
    larecomp::online_tables::Tick();  // online_tables.json: the game's stats views + session property names, once (a launcher reads it)
    TickCameraLook();           // cam_freelook: mouse -> gameplay camera lookaround
    TickRearView();             // rearview: the mirror's visible bit + placement, live
    TickRoadReflCars();         // mcla_gpu_road_reflection_cars_test (debug): log of a change + counts; changes nothing
    TickVibration();            // controller_vibration: stops a motor that was running when it went off
    RpcOnRaceTick();            // Discord RPC: race name + series/tournament standings
    ApplyAmbientDensityTuning();  // no-op unless an ambient cvar moved
    {
        const mc::guest_timing::Scope census(mc::guest_timing::Section::kCensus);
        TickTrafficProbe();       // mcla_traffic_probe / mcla_traffic_probe_spawn (debug)
    }
    ApplyFragTuneOverrides();     // re-asserts the fragment tune overrides
    ApplyRenderPhaseMask();       // perf_no_shadows, live
    ApplyLoadTimeDevOptions();    // keeps node+4 in sync for the load-time switches
    ApplyRubberBandLevel();       // forced AI difficulty tune index
    ApplyDifficultyPreset();      // difficulty_preset: whose tune table the AI races by
    ApplyRubberBandScales();      // AI catch-up / hold-back limits
    ApplyRubberBandLive();        // ...pushed into the AI racers of the race in progress
    mc::cinematic::TickScene();   // trailer toolkit: a scene armed by mcla_scene (hour, weather, traffic, time scale, settings); one string test when off
    mc::cinematic::director::Tick();  // trailer toolkit Director: runs the queued commands and publishes the snapshot (after the scene's tick, before the cars'); one setting read when off
    mc::cinematic::TickCars();    // trailer toolkit: the scene's cars (spawn, delete, the player's garage car) and their poses; one flag test when no scene uses cars
    LogRenderPhaseMaskOnce();     // a few samples of the real per-frame masks
    TickPlantedFrameStall();      // mcla_stall_frame_seconds (debug): parks this thread once, to check the frame stall watchdog's thread report
    g_frame_thread_id.store(larecomp::hangreport::CurrentThreadId(), std::memory_order_relaxed);  // the frame stall watchdog's thread report marks this thread
    g_frame_heartbeat.fetch_add(1, std::memory_order_relaxed);
}
#else // REXGLUE_HAS_XEO3_TARGET
// XEO3 stubs: empty implementations so the linker resolves codegen calls.

#include <rex/ppc/context.h>

void InitHooks() {}
void Patch_DeltaTimePre() {}
#endif // REXGLUE_HAS_XEO3_TARGET
