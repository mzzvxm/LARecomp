
# larecomp - ReXGlue Recompiled Project
#
# This file is yours to edit. 'rexglue migrate' will NOT overwrite it.
# SDK boilerplate (rexglue_project, rexglue_setup_target, the host settings) comes from the rexglue package.

cmake_minimum_required(VERSION 3.25)
project(larecomp LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# SQLite is server storage only: server programs and their tests compile the
# amalgamation as C; the game client (and local-mode stores) never link it.
#   SQLITE_THREADSAFE=1: serialized connections (Store also holds a mutex)
#   SQLITE_DQS=0: double-quoted string literals are identifiers, not strings
#   SQLITE_OMIT_LOAD_EXTENSION: no runtime extension loading in production
#   SQLITE_OMIT_DEPRECATED: no obsolete APIs needed by the wrapper
#   SQLITE_DEFAULT_FOREIGN_KEYS=1: foreign keys enforced by default
set(LARECOMP_SQLITE_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/sqlite/sqlite3.c")
add_library(larecomp_sqlite3 OBJECT "${LARECOMP_SQLITE_SOURCE}")
target_compile_definitions(larecomp_sqlite3 PRIVATE
    SQLITE_THREADSAFE=1 SQLITE_DQS=0 SQLITE_OMIT_LOAD_EXTENSION
    SQLITE_OMIT_DEPRECATED SQLITE_DEFAULT_FOREIGN_KEYS=1)
set_target_properties(larecomp_sqlite3 PROPERTIES POSITION_INDEPENDENT_CODE ON)
function(larecomp_enable_sqlite_store target)
    target_sources(${target} PRIVATE
        src/mc_engine/online/sqlite_store.cpp
        $<TARGET_OBJECTS:larecomp_sqlite3>)
    target_compile_definitions(${target} PRIVATE LARECOMP_RMR_SQLITE=1)
endfunction()

include(cmake/FetchNrd.cmake)
option(LARECOMP_PUBLIC_ARCHIVE_ONLY "Build the public archive without a game" OFF)
set(LARECOMP_PUBLIC_ARCHIVE "" CACHE FILEPATH "Link a public archive from a package into larecomp")
include(cmake/PrebuiltArchive.cmake)

option(LARECOMP_ASAN "Instrument the Windows host and Plume with AddressSanitizer" OFF)
include(cmake/ThinLto.cmake)
if(LARECOMP_ASAN)
    if(NOT WIN32 OR NOT CMAKE_C_COMPILER_ID STREQUAL "Clang"
       OR NOT CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC"
       OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang"
       OR NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC"
       OR NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
        message(FATAL_ERROR "LARECOMP_ASAN needs x64 Windows and clang-cl")
    endif()
    # Match the prebuilt SDK DLLs' CRT, including in a Debug host build.
    set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
endif()

# The SDK is a package (find_package) or, for development, a source folder built with the project.
#   -DREXSDK_DIR=<LAR-RXSDK checkout>   add_subdirectory (builds the SDK here)
#   -DCMAKE_PREFIX_PATH=<install>       an installed SDK (the launcher's prebuilt kit: tools/prebuilt-local)
# REXGLUE_REQUIRED_GRAPHICS_BACKENDS is gone (D3D12 on Windows and Vulkan are always built); the Xenia GPU drivers are
# modules the package stages next to the exe (rexgpu-xenos-d3d12, -vulkan, -null).
# Remove any include of the legacy generated/rexglue.cmake file before configuring.
if(REXSDK_DIR)
    add_subdirectory("${REXSDK_DIR}" rexglue-sdk)
else()
    find_package(rexglue 0.14.0 REQUIRED CONFIG)
endif()
if(APPLE AND NOT TARGET rex::gpu-xenos-vulkan)
    add_compile_definitions(LARECOMP_MAC_NATIVE_ONLY=1)
endif()
# The codegen output folder stays `generated` (larecomp_manifest.toml out_directory_path), not generated/default.
if(NOT LARECOMP_PUBLIC_ARCHIVE_ONLY AND NOT LARECOMP_PUBLIC_ARCHIVE)
    rexglue_project(larecomp OUTPUT_DIR generated)
endif()

# Package CPU level (applied to host code and, by default, translated code at the end of this file).
#   baseline   what the SDK builds for: x86-64 with SSE4.1, no -march flag from here. The default.
#   x86-64-v3  adds -march=x86-64-v3: AVX2, FMA, BMI1/BMI2, MOVBE, LZCNT, F16C (Intel Haswell and
#              later, AMD Excavator and Zen, the Steam Deck). The guest code gains from MOVBE (every
#              guest load and store byte-swaps), BMI2 and LZCNT (rlwinm, cntlzw) and inline FMA
#              (std::fma is a call into the C runtime at baseline). The executable then refuses to
#              start on a CPU without these (src/cpu_guard.cpp) and a build for another PC has to
#              be made with the launcher's Repair.
#   x86-64-v4  adds AVX-512 F, BW, CD, DQ and VL.
# The level is chosen when the build folder is configured; keep -march out of CMAKE_CXX_FLAGS.
set(LARECOMP_CPU_LEVEL "baseline" CACHE STRING "CPU level to compile larecomp for: baseline, x86-64-v3 or x86-64-v4")
set_property(CACHE LARECOMP_CPU_LEVEL PROPERTY STRINGS baseline x86-64-v3 x86-64-v4)
include(cmake/TranslatedCpu.cmake)
larecomp_validate_cpu_level("${LARECOMP_CPU_LEVEL}")
if(NOT LARECOMP_CPU_LEVEL STREQUAL "baseline")
    if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
        message(FATAL_ERROR "LARECOMP_CPU_LEVEL=${LARECOMP_CPU_LEVEL} is for x86-64 targets, not ${CMAKE_SYSTEM_PROCESSOR}")
    endif()
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        message(FATAL_ERROR "LARECOMP_CPU_LEVEL=${LARECOMP_CPU_LEVEL} needs Clang (or GCC), not ${CMAKE_CXX_COMPILER_ID}")
    endif()
endif()

set(LARECOMP_TRANSLATED_CPU "same" CACHE STRING
    "Translated code target: same, native, or CPU:signed-feature,...")
set(_translated_cpu "${LARECOMP_CPU_LEVEL}")
set(_translated_features "")
set(_translated_flags "")
set(_translated_fallback "")
if(NOT LARECOMP_TRANSLATED_CPU STREQUAL "same")
    larecomp_resolve_translated_cpu("${LARECOMP_TRANSLATED_CPU}" "${CMAKE_CURRENT_SOURCE_DIR}/src/cpu_features.inc"
        _translated_cpu _translated_features _translated_flags _translated_fallback)
endif()
string(JOIN "," _translated_features_text ${_translated_features})
configure_file(cmake/cpu_target.h.in "${CMAKE_CURRENT_BINARY_DIR}/cpu_target.h" @ONLY)

# Developer tools: code for the people who work on the game, never in a release. OFF by default: with it off there is no key and no
# code of them in the build (the compile definition LARECOMP_DEV_TOOLS is not set; the compare keys' two settings stay as debug-only
# rows that nothing reads). Configure with
#   -DLARECOMP_DEV_TOOLS=ON
# for a test or play build. It is set for every target of this project (the renderer reads one of the tools' state too).
#   the compare keys (src/mc_engine/display/effect_compare.cpp): F1 turns the selected graphics effect off and on to see what it does,
#   F12 selects the next effect (bounce light, contact shadows, sun shafts, ambient occlusion, shadow filter, self-reflections).
#   the SDK's console (rexglue 0.11 opens its debug console on the grave accent key, ui.bind.console, in every program): without the
#   option LarecompApp::StartOverlays locks that key to "no key", so no player can open it.
option(LARECOMP_DEV_TOOLS "Developer tools: the compare keys (F1 flips an effect, F12 picks the effect) and the SDK's console key (grave accent). Not for a release build" OFF)
if(LARECOMP_DEV_TOOLS)
    add_compile_definitions(LARECOMP_DEV_TOOLS=1)
endif()
if(LARECOMP_PUBLIC_ARCHIVE_ONLY OR LARECOMP_PUBLIC_ARCHIVE)
    larecomp_prebuilt_key()
endif()
if(LARECOMP_PUBLIC_ARCHIVE)
    rexglue_project(larecomp OUTPUT_DIR generated)
endif()

if(MINGW)
    # llvm-mingw (Clang with lld, libc++ and mingw-w64 on the UCRT): the build for a PC
    # without Visual Studio. The SDK has to be built with the same toolchain (libc++ and the
    # Microsoft STL do not mix). __try/__except (mc_engine/camera/camera_look.cpp) needs
    # -fms-extensions, and mingw-w64 assumes Windows 7 (_WIN32_WINNT 0x601) where the
    # Windows SDK assumes the current Windows. Both as the SDK sets them for itself.
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fms-extensions>)
    add_compile_definitions(_WIN32_WINNT=0x0A00)
    # No -fasync-exceptions for the generated code: for a MinGW target the Clang driver drops
    # it ("argument unused", on every file), and passed to the compiler itself it has crashed
    # Clang in SimplifyCFG. A fault inside a guest __try scope is therefore not caught with
    # this toolchain; the generated code of this game has no such scope. The sources carry
    # the list as it was when the file was included, so it is set again.
    # CHECK (0.11): rexglue_setup_target applies ${REXGLUE_RECOMP_OPTIONS} to the larecomp_recompiled object library itself
    # (target_compile_options), so removing the option from the variable here, before it, is all that is needed. Does the
    # 0.11 option list still carry -fasync-exceptions for MinGW (rexglue_recomp_options: "always on Windows")?
    list(REMOVE_ITEM REXGLUE_RECOMP_OPTIONS -fasync-exceptions)
endif()

# Sources
# Monocypher (nick keys and tickets, thirdparty/monocypher) is C99 that also
# compiles as C++; the project only enables CXX.
set_source_files_properties(thirdparty/monocypher/monocypher.c PROPERTIES LANGUAGE CXX)

set(LARECOMP_SOURCES
    src/main.cpp
    # GX: launcher settings catalog.
    src/settings_ui/action.cpp
    src/settings_ui/export.cpp
    src/larecomp_app.cpp
    # MF machine facts
    src/machine_facts/document.cpp
    src/machine_facts/machine_facts.cpp
    src/spdlog_console.cpp
    # LARecomp's side of the rexglue settings: the owners, the aliases of the old names, the by-name API.
    src/settings/larecomp_settings.cpp
    src/crash_handler.cpp
    # The thread report of a hung close (hang_report.h): the operating system's side.
    src/hang_report_os.cpp
    src/title_memory.cpp
    # The game's and the PC's memory in the log, on Linux and Windows.
    src/memory_line.cpp
    # The named object a running game holds, so the launcher can tell the game runs without listing processes.
    src/game_marker.cpp

    src/mc_engine/core/threading.cpp
    src/mc_engine/core/fma_fast.cpp

    # Thread priorities for every OS (os/thread_priority.h). The shader pack library and its tool
    # expect this file from whoever links them.
    src/os/thread_priority.cpp
    src/os/process_uptime.cpp
    # Thread QoS: the process and the critical threads are marked as the foreground work on Windows (os/thread_qos.h).
    src/os/thread_qos.cpp
    # The launcher's AppImage variables are removed from the game's environment at start (os/appimage_env.h).
    src/os/appimage_env.cpp
    # The guest's Sleep on Linux: a yield and a sleep that signals do not cut short (os/thread_yield.h).
    src/os/thread_yield.cpp
    # An HTTPS GET on Linux through the system's libcurl, loaded at run time (os/curl_get.h): the real-world weather's request.
    src/os/curl_get.cpp
    # SIGTERM, SIGINT and SIGHUP end the game like the window's close button (Linux; os/shutdown_signals.h).
    src/os/shutdown_signals.cpp
    # What the file chooser gave and the typed path the wizards fall back to (os/file_pick.h; the ISO installer and the save importer).
    src/os/file_pick.cpp

    # Steering wheel support.
    src/mc_engine/wheel/wheel_fake.cpp
    src/mc_engine/wheel/wheel_input.cpp
    src/mc_engine/wheel/wheel_ffb.cpp
    src/mc_engine/wheel/wheel_dinput.cpp

    # Guest hooks, one file per category. hooks.cpp holds InitHooks and the
    # per-frame Patch_DeltaTimePre; hooks_internal.h is what the files share.
    src/mc_engine/hooks/hooks.cpp
    src/mc_engine/hooks/ui.cpp
    src/mc_engine/hooks/ui_theme.cpp
    src/mc_engine/hooks/ui_smooth.cpp
    src/mc_engine/hooks/world_tuning.cpp
    src/mc_engine/hooks/render_phases.cpp
    src/mc_engine/hooks/cascade_schedule.cpp
    src/mc_engine/hooks/cascade_fit.cpp
    src/mc_engine/hooks/guest_timing.cpp
    src/mc_engine/hooks/frame_timing.cpp
    src/mc_engine/hooks/frame_pacing.cpp
    src/mc_engine/hooks/timer_precision.cpp
    src/mc_engine/hooks/replay_check.cpp
    src/mc_engine/hooks/timing_log.cpp
    src/mc_engine/hooks/graphics.cpp
    src/mc_engine/hooks/dev_options.cpp
    src/mc_engine/hooks/display_gamma.cpp
    src/mc_engine/hooks/camera.cpp
    src/mc_engine/hooks/vehicle.cpp
    src/mc_engine/hooks/vehicle_records.cpp
    src/mc_engine/hooks/song_stats.cpp
    src/mc_engine/hooks/music_passthrough_seek.cpp
    src/mc_engine/hooks/car_damage_texture.cpp
    src/mc_engine/hooks/freed_textures.cpp
    src/mc_engine/hooks/showroom.cpp
    src/mc_engine/hooks/part_menu.cpp
    src/mc_engine/hooks/rim_index.cpp
    src/mc_engine/hooks/tire_choice.cpp
    src/mc_engine/hooks/player_limits.cpp
    src/mc_engine/hooks/owned_cars.cpp
    src/mc_engine/hooks/owned_cars_ui.cpp
    src/mc_engine/hooks/statechart_table.cpp
    src/mc_engine/hooks/vehicle_rename_ui.cpp
    src/mc_engine/hooks/vehicle_sort.cpp
    src/mc_engine/hooks/rubberband.cpp
    src/mc_engine/hooks/vinyl.cpp
    src/mc_engine/hooks/vinyl_blank_row.cpp
    src/mc_engine/hooks/vinyl_shapes.cpp
    src/mc_engine/hooks/vinyl_batch.cpp
    src/mc_engine/hooks/vinyl_prefetch_policy.cpp
    src/mc_engine/hooks/pump_wake.cpp
    src/mc_engine/hooks/photo_mode.cpp
    src/mc_engine/hooks/readback_window.cpp
    src/mc_engine/hooks/mods.cpp
    src/mc_engine/hooks/discord.cpp
    src/mc_engine/hooks/audio_mixer.cpp
    src/mc_engine/hooks/lowcpu_probe.cpp
    src/mc_engine/hooks/water_grid.cpp
    src/mc_engine/hooks/race_snapshot.cpp
    src/mc_engine/hooks/job_workers.cpp
    src/mc_engine/hooks/script_aes.cpp
    src/mc_engine/hooks/diagnostics.cpp
    src/mc_engine/hooks/swf_string_pool.cpp
    src/mc_engine/hooks/vibration.cpp
    src/mc_engine/hooks/stick_deadzone.cpp
    src/mc_engine/hooks/warper.cpp
    src/mc_engine/hooks/race_camera.cpp
    src/mc_engine/hooks/local_races.cpp
    src/mc_engine/hooks/small_pool_guard.cpp
    src/mc_engine/hooks/car_model_name_guard.cpp
    src/mc_engine/hooks/brain_route_guard.cpp
    src/mc_engine/hooks/car_pack_guard.cpp
    src/mc_engine/hooks/drawable_guard.cpp
    src/mc_engine/hooks/picture_copy_guard.cpp
    src/mc_engine/hooks/anim_node_check.cpp
    src/mc_engine/hooks/shader_var_guard.cpp
    src/mc_engine/hooks/stream_queue.cpp
    src/mc_engine/hooks/ui_state_trace.cpp
    src/mc_engine/hooks/ui_transitions.cpp
    src/mc_engine/hooks/photo_album.cpp
    src/mc_engine/hooks/photo_export.cpp
    src/mc_engine/hooks/photo_still.cpp
    src/mc_engine/hooks/rear_view.cpp
    src/mc_engine/hooks/traffic_shadow.cpp
    src/mc_engine/hooks/traffic_probe.cpp
    src/mc_engine/hooks/traffic_step.cpp
    src/mc_engine/hooks/traffic_lean.cpp
    src/mc_engine/hooks/traffic_trace.cpp
    src/mc_engine/hooks/headlight_points.cpp
    src/mc_engine/hooks/road_reflection_cars_test.cpp
    src/mc_engine/hooks/title_road_plane.cpp
    src/mc_engine/hooks/script_input.cpp
    src/mc_engine/hooks/checkpoint_sweep.cpp
    src/mc_engine/hooks/state_watch.cpp
    src/mc_engine/hooks/checkpoint_effect_fade.cpp
    src/mc_engine/hooks/livery_input.cpp
    src/mc_engine/hooks/neon_pulse.cpp
    src/mc_engine/hooks/neon_light.cpp
    src/mc_engine/hooks/neon_limit.cpp
    src/mc_engine/hooks/window_tint_limit.cpp
    src/mc_engine/hooks/taillight_color.cpp
    src/mc_engine/hooks/inflate_fast.cpp
    src/mc_engine/hooks/host_helpers.cpp
    src/mc_engine/hooks/race_line.cpp
    src/mc_engine/hooks/vol_lamps.cpp
    src/mc_engine/hooks/lzx_native.cpp
    src/mc_engine/hooks/damaged_file.cpp
    src/mc_engine/hooks/archive_read.cpp
    src/mc_engine/hooks/read_retry.cpp
    src/mc_engine/ui/damaged_file_notice.cpp

    src/mc_engine/core/guest_profiler.cpp
    src/mc_engine/gameplay/carbon_parts.cpp
    src/mc_engine/menus/pause_menu.cpp
    src/mc_engine/core/config_save.cpp
    src/mc_engine/core/player_save.cpp
    src/mc_engine/menus/debug_menu.cpp
    src/mc_engine/menus/debug_menu_pages.cpp
    src/mc_engine/menus/ui_palette.cpp
    src/mc_engine/menus/swf_dom.cpp
    src/mc_engine/menus/swf_import.cpp
    src/mc_engine/menus/ui_forms.cpp
    src/mc_engine/menus/string_table.cpp
    src/mc_engine/core/string_dumper.cpp
    src/mc_engine/camera/menu_camera.cpp
    src/mc_engine/camera/final_camera.cpp
    src/mc_engine/input/map_mouse.cpp
    src/mc_engine/input/menu_mouse.cpp
    src/mc_engine/input/cursor_hide.cpp
    src/mc_engine/input/input_state.cpp
    src/mc_engine/input/steam_echo.cpp
    src/mc_engine/input/mouse_look.cpp
    src/mc_engine/input/menu_drag_diag.cpp
    src/mc_engine/camera/camera_look.cpp
    src/mc_engine/camera/camera_trace.cpp
    src/mc_engine/menus/display_menu.cpp
    src/mc_engine/display/display_mode.cpp
    src/mc_engine/display/window_icon.cpp
    src/mc_engine/display/ultrawide.cpp
    src/mc_engine/hooks/run_ready.cpp
    src/mc_engine/menus/frame_generation_menu.cpp
    src/mc_engine/menus/upscaling_menu.cpp
    src/mc_engine/keyboard_native.cpp
    src/mc_engine/gameplay/time_of_day.cpp

    # Trailer toolkit capture mode: the fixed step, the frame gate and the scene clock (maths in capture_core), and the take folder (names, memory plan,
    # host ring, take.json in take_folder). Inert unless a scene's capture key or one of the debug cvars mcla_capture_fps / mcla_fixed_step_fps asks.
    src/mc_engine/cinematic/capture_core.cpp
    src/mc_engine/cinematic/capture_visual.cpp
    src/mc_engine/cinematic/take_folder.cpp
    src/mc_engine/cinematic/take_file.cpp
    src/mc_engine/cinematic/capture_mode.cpp

    # Trailer toolkit: the take's sound. On rexglue 0.11 a take holds the tap in front of the output device (music/audio_tap.h, made by audio_output.h),
    # pulls the SDK's mix itself and gates the game's audio callback (hooks/audio_mixer.cpp); the sample books, the session and the WAV file are in capture_audio_core.
    src/mc_engine/cinematic/capture_audio_core.cpp
    src/mc_engine/cinematic/capture_audio.cpp

    # Trailer toolkit: the scene file (parser, timeline, clock), its runner and the script native call shim.
    # Inert unless the debug cvar mcla_scene names a scene file.
    src/mc_engine/cinematic/scene.cpp
    src/mc_engine/cinematic/spots.cpp
    src/mc_engine/cinematic/state_log_core.cpp
    src/mc_engine/cinematic/state_log.cpp
    src/mc_engine/cinematic/scene_runtime.cpp
    src/mc_engine/cinematic/camera.cpp
    src/mc_engine/cinematic/camera_runtime.cpp
    src/mc_engine/cinematic/freecam.cpp
    src/mc_engine/cinematic/freecam_runtime.cpp
    src/mc_engine/cinematic/native_call.cpp
    # ... and the scene's cars: spawn / delete / the player's garage car through the natives, the registry of poses for the camera.
    src/mc_engine/cinematic/car_registry.cpp
    src/mc_engine/cinematic/path_follow.cpp
    src/mc_engine/cinematic/car_spawn.cpp
    src/mc_engine/cinematic/ambient_car.cpp
    src/mc_engine/cinematic/cars.cpp
    src/mc_engine/cinematic/scene_seed.cpp
    # The Director's world knowledge (package C): the atlas of lamps, roads and lanes, garages and cars decoded from guest memory (atlas_core, pure), its
    # JSON answers (atlas_answers: empty until the command layer's director.h is in the tree) and the `atlas.dump` / `query.*` commands (handlers_world).
    src/mc_engine/cinematic/director/atlas_core.cpp
    src/mc_engine/cinematic/director/atlas_answers.cpp
    src/mc_engine/cinematic/director/handlers_world.cpp
    # The scene's split track drives the renderer's before-and-after view.
    src/mc_engine/cinematic/split_runtime.cpp

    # The Director shares one command layer between the panel, scene files and remote clients.
    # Inert unless the debug setting mcla_director is on. The pure files (json, command, line_server, scene_edit, director_math, png_writer) have larecomp_director_test
    # and larecomp_scene_edit_test; director_runtime and the handlers_* files are the game side. Package C's world queries (handlers_world.cpp) are added below.
    src/mc_engine/cinematic/director/json.cpp
    src/mc_engine/cinematic/director/command.cpp
    src/mc_engine/cinematic/director/line_server.cpp
    src/mc_engine/cinematic/director/scene_edit.cpp
    src/mc_engine/cinematic/director/director_math.cpp
    src/mc_engine/cinematic/director/png_writer.cpp
    src/mc_engine/cinematic/director/director_runtime.cpp
    src/mc_engine/cinematic/director/handlers_input.cpp
    src/mc_engine/cinematic/director/handlers_transport.cpp
    src/mc_engine/cinematic/director/handlers_denoiser_reference.cpp
    src/mc_engine/cinematic/director/handlers_scene.cpp
    src/mc_engine/cinematic/director/handlers_camera.cpp
    src/mc_engine/cinematic/director/handlers_cars.cpp
    src/mc_engine/cinematic/director/handlers_capture.cpp
    # the Director panel's own needs: path.set (a route written again) and the camera's path in the snapshot
    src/mc_engine/cinematic/director/handlers_panel.cpp

    src/mc_engine/gameplay/achievement_awards.cpp
    src/mc_engine/gameplay/achievement_test.cpp
    src/mc_engine/gameplay/map_warp.cpp
    src/mc_engine/gameplay/real_weather.cpp
    src/mc_engine/gameplay/squash_stretch.cpp
    src/mc_engine/gameplay/garage_fixes.cpp
    src/mc_engine/gameplay/garage_fixes_open.cpp
    src/mc_engine/gameplay/garage_part_unlock.cpp
    src/mc_engine/gameplay/borrowed_part_slots.cpp
    src/mc_engine/hooks/part_attach_guard.cpp
    src/mc_engine/gameplay/car_part_owner.cpp
    src/mc_engine/gameplay/car_mesh_fixes.cpp
    src/mc_engine/gameplay/tire_camber.cpp
    src/mc_engine/gameplay/tire_offset.cpp
    src/mc_engine/gameplay/hud_units.cpp
    src/mc_engine/input/adaptive_triggers.cpp
    src/mc_engine/input/steering_feedback.cpp
    src/mc_engine/input/steering_trace.cpp
    src/mc_engine/input/pad_response.cpp
    src/mc_engine/input/device_watch.cpp
    src/mc_engine/input/impulse_triggers.cpp
    src/mc_engine/input/impulse_wgi.cpp
    src/mc_engine/gameplay/wheel_slip.cpp
    src/mc_engine/gameplay/career_event_scripts.cpp
    src/mc_engine/gameplay/cutscene_gallery.cpp
    src/mc_engine/core/texture_dump.cpp
    src/mc_engine/core/boot_progress.cpp

    # Trailer toolkit: the game's own UI on and off (the HUD alpha, its scene track). Inert at alpha 1.
    src/mc_engine/cinematic/hud.cpp
    src/mc_engine/cinematic/hud_track.cpp
    src/mc_engine/cinematic/hud_runtime.cpp

    # Custom MP3 radio: <exe>/music/*.mp3 injected into mcMusicManager, decoded
    # and played on the host (Media Foundation + XAudio2).
    src/mc_engine/mp3custom/mp3custom.cpp
    src/mc_engine/mp3custom/mp3_player.cpp

    # Native custom music: <exe>/music/*.mp3 -> real radio entries, real cues and
    # real streaming wave banks, packed into the mod archive.
    src/mc_engine/music/audio_dat.cpp
    src/mc_engine/music/wave_bank.cpp
    src/mc_engine/music/custom_music.cpp

    # Modloader: models/<mod>/<asset>.obj -> xarchive_mods.rpf
    src/mc_engine/modloader/aes256.cpp
    src/mc_engine/modloader/archive_key.cpp
    src/mc_engine/modloader/rpf3.cpp
    src/mc_engine/modloader/xcompress.cpp
    src/mc_engine/modloader/picture_dict.cpp
    src/mc_engine/modloader/lzx_encode.cpp
    src/mc_engine/modloader/objmesh.cpp
    src/mc_engine/modloader/gltf.cpp
    src/mc_engine/modloader/rsc5.cpp
    src/mc_engine/modloader/placement_repair.cpp
    src/mc_engine/modloader/rsc5_compact.cpp
    src/mc_engine/modloader/texture.cpp
    src/mc_engine/modloader/content_merge.cpp
    src/mc_engine/modloader/gtr_lists.cpp
    src/mc_engine/modloader/gtr_restore.cpp
    src/mc_engine/modloader/stock_cars.cpp
    src/mc_engine/modloader/dlc_content.cpp
    src/mc_engine/modloader/archive_mount.cpp
    src/mc_engine/modloader/archive_build.cpp
    src/mc_engine/modloader/modloader.cpp
    src/mc_engine/modloader/rim_shop.cpp
    src/mc_engine/modloader/build_cache.cpp

    # Runtime features backed by per-mod sidecar data.
    src/mc_engine/modloader/features/mod_data.cpp
    src/mc_engine/modloader/features/mod_glows.cpp
    src/mc_engine/modloader/features/mod_breakables.cpp
    src/mc_engine/modloader/features/mod_lights.cpp
    src/mc_engine/modloader/features/mod_bodykits.cpp
    src/mc_engine/modloader/features/mod_rig.cpp

    # Online (split out of hooks.cpp): tournament / System Link / Xbox LIVE
    src/mc_engine/online/online_common.cpp
    src/mc_engine/online/tournament.cpp
    src/mc_engine/online/tournament_schedule.cpp
    src/mc_engine/online/tournament_awards.cpp
    src/mc_engine/online/system_link.cpp
    src/mc_engine/online/relay_info.cpp
    src/mc_engine/online/relay_info_config.cpp
    src/mc_engine/online/server_alias_game.cpp
    src/mc_engine/online/server_auto_control.cpp
    src/mc_engine/online/name_resolver_game.cpp
    src/mc_engine/online/server_auto_game.cpp
    src/mc_engine/online/online_speak_live.cpp
    src/mc_engine/online/online_toast.cpp
    src/mc_engine/online/chat/chat.cpp
    src/mc_engine/online/vote_kick/vote_kick.cpp
    src/mc_engine/online/vote_kick/gamer_list_button.cpp
    src/mc_engine/online/cosmetic_repair.cpp
    src/mc_engine/online/xbox_live.cpp
    src/mc_engine/online/friends/friends.cpp
    src/mc_engine/online/friends/friends_ui.cpp
    # Names behind the numbers Rate My Ride and the leaderboards give their players.
    src/mc_engine/online/known_players.cpp
    src/mc_engine/online/privileges.cpp
    src/mc_engine/online/ranked_arbitration.cpp
    src/mc_engine/online/race_props.cpp
    src/mc_engine/online/car_guard.cpp
    src/mc_engine/online/remote_players.cpp
    src/mc_engine/gameplay/own_hardtop.cpp
    src/mc_engine/online/stock_physics.cpp
    src/mc_engine/online/session_limits.cpp
    src/mc_engine/online/max_players.cpp
    src/mc_engine/online/net_sweep.cpp
    src/mc_engine/online/net_pool.cpp
    src/mc_engine/online/net_places.cpp
    src/mc_engine/online/opponent_audio.cpp
    src/mc_engine/online/net_peer_list.cpp
    src/mc_engine/online/net_race.cpp
    src/mc_engine/online/race_ranks.cpp
    src/mc_engine/online/net_sync_rate.cpp
    # online_tables.json: the stats views + session property names the game holds in memory, for the launcher.
    src/mc_engine/online/online_tables.cpp
    src/mc_engine/online/online_tables_core.cpp
    # Server browser: relay list, rooms, joining a picked room.
    src/mc_engine/online/server_browser/browser_client.cpp
    src/mc_engine/online/server_browser/browser_query.cpp
    src/mc_engine/online/server_browser/browser_join.cpp
    src/mc_engine/online/server_browser/join_server.cpp
    src/mc_engine/online/server_browser/browser_ui.cpp
    # Online identity (F7): the key that owns the gamertag, its XUID, the
    # nick proof to relays that check, backup and recovery code.
    # (identity_core, identity_net and identity_rename are the SDK-free halves larecomp_online_tool links too.)
    src/mc_engine/online/identity/identity_core.cpp
    src/mc_engine/online/identity/identity_net.cpp
    src/mc_engine/online/identity/identity_rename.cpp
    src/mc_engine/online/identity/identity_store.cpp
    src/mc_engine/online/identity/identity_client.cpp
    src/mc_engine/online/identity/identity_ui.cpp
    src/mc_engine/online/identity/site_link.cpp
    thirdparty/monocypher/monocypher.c
    # Mod browser and the mod check/download the server browser uses too.
    src/mc_engine/modloader/modsbrowser/mod_download.cpp
    src/mc_engine/modloader/modsbrowser/mod_browser_ui.cpp

    # Rate My Ride: the rlUpload "RateMyRide" table served by our own backend
    # (local store, or larecomp_rmr_server shared with the other players).
    src/mc_engine/online/rate_my_ride/rate_my_ride.cpp
    src/mc_engine/online/rate_my_ride/rmr_client.cpp
    src/mc_engine/online/rate_my_ride/rmr_protocol.cpp
    src/mc_engine/online/rate_my_ride/rmr_store.cpp
    src/mc_engine/online/rate_my_ride/rmr_net.cpp

    # Leaderboards: the LIVE stats views served by the same backend.
    src/mc_engine/online/leaderboards/leaderboards.cpp
    src/mc_engine/online/leaderboards/lb_client.cpp
    src/mc_engine/online/leaderboards/lb_protocol.cpp
    src/mc_engine/online/leaderboards/lb_store.cpp

    # MILESTONE 0 - temporary passive instrumentation, cvar-gated (default off).
    # Remove this line and the src/native_probe/ directory once the Native
    # Graphics Runtime research is closed.
    src/native_probe/mcla_gfx_probe.cpp

    # MCLA Native Graphics Runtime (permanent). Incremental replacement of the
    # Xenia-provided graphics backend; everything is inert until the
    # mcla_native_gfx cvar exists and is enabled.
    src/native_gfx/shader_identity.cpp
    src/native_gfx/vertex_declaration.cpp
    src/native_gfx/draw_slicing.cpp
    src/native_gfx/native_gfx.cpp
    src/native_gfx/hooks.cpp
    src/native_gfx/telemetry.cpp
    src/native_gfx/geometry.cpp
    src/native_gfx/guest/guest_fence.cpp
    src/native_gfx/guest/occlusion.cpp
    src/native_gfx/guest/texture_registry.cpp
    src/native_gfx/guest/texture_ownership.cpp
    src/native_gfx/guest/resource_lock.cpp
    src/native_gfx/guest/vblank_probe.cpp
    src/native_gfx/nocp/guest_gpu.cpp
    src/native_gfx/nocp/nocp_app.cpp
    # The no-command-processor renderer as an in-process Xenos driver (gpu.driver = larecomp).
    src/native_gfx/nocp/nocp_driver.cpp
    src/native_gfx/guest/host_heap.cpp
    src/native_gfx/guest/host_resource_heap.cpp
    src/native_gfx/guest/guest_constants.cpp
    src/native_gfx/guest/render_state.cpp
    src/native_gfx/guest/sampler_state.cpp
    src/native_gfx/guest/guest_resources.cpp
    src/native_gfx/guest/texture_format.cpp
    src/native_gfx/guest/vertex_fetch_decode.cpp
    src/native_gfx/d3d12/constant_upload.cpp
    src/native_gfx/d3d12/context.cpp
    src/native_gfx/d3d12/device_manager.cpp
    src/native_gfx/d3d12/swapchain.cpp
    src/native_gfx/d3d12/first_draw.cpp
    src/native_gfx/d3d12/frame_capture.cpp
    src/native_gfx/d3d12/render_target_pool.cpp
    src/native_gfx/d3d12/renderdoc_hook.cpp
    src/native_gfx/d3d12/image_dump.cpp
    src/native_gfx/d3d12/memory_census.cpp
    src/native_gfx/d3d12/pipeline_cache.cpp
    src/native_gfx/d3d12/presenter_output.cpp
    src/native_gfx/d3d12/resource_cache.cpp
    src/native_gfx/d3d12/shader_db.cpp
    src/native_gfx/d3d12/texture_binding.cpp
    src/native_gfx/d3d12/texture_cache.cpp
    src/native_gfx/d3d12/topology_expand.cpp
    src/native_gfx/d3d12/blit_pass.cpp
    src/native_gfx/d3d12/fxaa_pass.cpp
    src/native_gfx/d3d12/external_blit.cpp
    src/native_gfx/d3d12/gamma_pass.cpp
    src/native_gfx/d3d12/tonemap_pass.cpp
    src/native_gfx/d3d12/d3d12_smoke_triangle.cpp
    src/native_gfx/d3d12/gpu_profiler.cpp
    src/native_gfx/d3d12/barrier_batch.cpp
    src/native_gfx/d3d12/untile_pass.cpp

    src/achievement_metadata.cpp

    src/discord_rpc/rpc_client.cpp
    src/discord_rpc/discord_rpc.cpp
    src/discord_rpc/discord_hooks.cpp

    src/isoinstaller/larecomp_iso_installer.cpp
    src/isoinstaller/install_wizard_dialog.cpp
    src/saveporter/larecomp_save_porter.cpp
    src/profile/larecomp_profile_store.cpp
    src/profile/larecomp_profile_picker.cpp
    src/mc_engine/ui/renderer_notice.cpp
    src/bootprogress/larecomp_boot_progress.cpp
    src/bootprogress/larecomp_shader_build.cpp
    src/bootprogress/larecomp_city_pack.cpp
    src/bootprogress/larecomp_pipeline_build.cpp
    src/mc_engine/ui/fonts/larecomp_embedded_fonts.cpp
    src/mc_engine/ui/imgui_theme.cpp
    src/mc_engine/ui/debug_overlay.cpp
    src/gpu/performance_card.cpp
    src/mc_engine/ui/controller_toast.cpp
    src/mc_engine/ui/wheel_setup.cpp
    src/mc_engine/ui/mod_file_toast.cpp
    src/mc_engine/ui/save_notice.cpp
    src/mc_engine/ui/pad_vendor.cpp
    src/mc_engine/core/restart.cpp
    src/mc_engine/ui/gamepad.cpp
    src/mc_engine/ui/settings.cpp
    src/mc_engine/ui/achievements.cpp
    src/mc_engine/ui/kerning.cpp
    # The Director panel: the ImGui dialog and its pure parts (the timeline, the world gizmos, the panel's logic; larecomp_director_panel_test).
    src/mc_engine/ui/director_panel.cpp
    src/mc_engine/ui/director_timeline.cpp
    src/mc_engine/ui/director_gizmos.cpp
    src/mc_engine/ui/director_panel_core.cpp
)
# The developer tools' sources are in the build only with -DLARECOMP_DEV_TOOLS=ON (see the option above).
if(LARECOMP_DEV_TOOLS)
    list(APPEND LARECOMP_SOURCES src/mc_engine/display/effect_compare.cpp)
endif()
# The HUD track's parser and evaluation (src/mc_engine/cinematic/hud_track.h) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_hud_track_test, then run <build dir>/larecomp_hud_track_test (exit 0 = passed).
add_executable(larecomp_texture_endian_test EXCLUDE_FROM_ALL
    src/native_gfx/guest/texture_endian_test.cpp src/native_gfx/guest/texture_format.cpp)
target_include_directories(larecomp_texture_endian_test PRIVATE src src/compat/linux)
target_link_libraries(larecomp_texture_endian_test PRIVATE rex::sdk)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
    if(MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        target_compile_options(larecomp_texture_endian_test PRIVATE /clang:-msse4.1)
    elseif(NOT MSVC)
        target_compile_options(larecomp_texture_endian_test PRIVATE -msse4.1)
    endif()
endif()
add_executable(larecomp_list_diagnostic_test EXCLUDE_FROM_ALL src/mc_engine/menus/list_diagnostic_test.cpp)
add_executable(larecomp_dev_requests_test EXCLUDE_FROM_ALL src/mc_engine/hooks/dev_requests_test.cpp)
add_executable(larecomp_draw_slicing_test EXCLUDE_FROM_ALL
    src/native_gfx/draw_slicing_test.cpp src/native_gfx/draw_slicing.cpp)

# guest::Call with a hook's own registers, and the test of a bought part (src/mc_engine/hooks/part_bought.h): no game.
#   cmake --build <build dir> --target larecomp_guest_call_test, then run it (exit 0 = passed).
add_executable(larecomp_guest_call_test EXCLUDE_FROM_ALL src/guest_call_test.cpp)
target_include_directories(larecomp_guest_call_test PRIVATE src)
target_link_libraries(larecomp_guest_call_test PRIVATE rex::sdk)
# The vinyl shape-prefetch gate (src/mc_engine/hooks/vinyl_prefetch_policy.h):
#   cmake --build <build dir> --target larecomp_vinyl_prefetch_gate_test, then run it (exit 0 = passed).
add_executable(larecomp_vinyl_prefetch_gate_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/vinyl_prefetch_gate_test.cpp src/mc_engine/hooks/vinyl_prefetch_policy.cpp)
target_include_directories(larecomp_vinyl_prefetch_gate_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_vinyl_prefetch_gate_test PRIVATE cxx_std_20)
# The text pool of the UI movies (src/mc_engine/hooks/swf_string_pool_rules.h): no game, no SDK.
add_executable(larecomp_swf_string_pool_rules_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/swf_string_pool_rules_test.cpp)
target_compile_features(larecomp_swf_string_pool_rules_test PRIVATE cxx_std_20)
# The car damage texture's registry (src/mc_engine/hooks/car_damage_texture.h): no game, no SDK.
add_executable(larecomp_car_damage_texture_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/car_damage_texture_test.cpp)
target_include_directories(larecomp_car_damage_texture_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_car_damage_texture_test PRIVATE cxx_std_20)
# Emptying the effect slots that hold a destroyed texture (src/mc_engine/hooks/freed_textures.h): no game, no SDK.
add_executable(larecomp_freed_textures_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/freed_textures_test.cpp)
target_include_directories(larecomp_freed_textures_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_freed_textures_test PRIVATE cxx_std_20)
# What the car check says, to whom and when (no game memory).
#   cmake --build <build dir> --target larecomp_car_guard_rules_test, then run <build dir>/larecomp_car_guard_rules_test (exit 0 = passed).
add_executable(larecomp_car_guard_rules_test EXCLUDE_FROM_ALL src/mc_engine/online/car_guard_rules_test.cpp)
target_include_directories(larecomp_car_guard_rules_test PRIVATE src/mc_engine/online)
target_compile_features(larecomp_car_guard_rules_test PRIVATE cxx_std_20)
# A save the player asks for (src/mc_engine/core/player_save_rules.h): no game, no SDK.
add_executable(larecomp_player_save_test EXCLUDE_FROM_ALL
    src/mc_engine/core/player_save_test.cpp)
target_include_directories(larecomp_player_save_test PRIVATE src/mc_engine/core)
target_compile_features(larecomp_player_save_test PRIVATE cxx_std_20)
# Our rows in the garage's menu files, the game's or a mod's (src/mc_engine/hooks/menu_xml_rules.h): no game, no SDK.
add_executable(larecomp_menu_xml_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/menu_xml_rules_test.cpp)
target_include_directories(larecomp_menu_xml_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_menu_xml_test PRIVATE cxx_std_20)
# The mark an owned car needs for the garage to keep it (src/mc_engine/hooks/owned_car_mark.h): no game, no SDK.
add_executable(larecomp_owned_car_mark_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/owned_car_mark_test.cpp)
target_include_directories(larecomp_owned_car_mark_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_owned_car_mark_test PRIVATE cxx_std_20)
# The wheel Rate My Ride keeps on the player's own car (src/mc_engine/hooks/rim_own_ride.h): no game, no SDK.
add_executable(larecomp_rim_own_ride_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/rim_own_ride_test.cpp)
target_include_directories(larecomp_rim_own_ride_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_rim_own_ride_test PRIVATE cxx_std_20)
# Rate My Ride's words for an empty list while online is off (rmr_offline_words.h): no game, no SDK.
add_executable(larecomp_rmr_offline_words_test EXCLUDE_FROM_ALL
    src/mc_engine/online/rate_my_ride/rmr_offline_words_test.cpp)
target_compile_features(larecomp_rmr_offline_words_test PRIVATE cxx_std_20)
add_executable(larecomp_vinyl_finalize_guard_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/vinyl_finalize_guard_test.cpp)
target_include_directories(larecomp_vinyl_finalize_guard_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_vinyl_finalize_guard_test PRIVATE cxx_std_20)
if(APPLE)
    add_executable(larecomp_mac_crash_report_test EXCLUDE_FROM_ALL src/crash_report_macos_test.cpp)
    target_include_directories(larecomp_mac_crash_report_test PRIVATE src)
    target_link_libraries(larecomp_mac_crash_report_test PRIVATE rex::base)
    rexglue_link_host_allocator(larecomp_mac_crash_report_test)
    add_executable(larecomp_mac_compat_test EXCLUDE_FROM_ALL src/os/mac_compat_test.cpp src/gpu/cycles.cpp)
    target_include_directories(larecomp_mac_compat_test PRIVATE src)
endif()
# The pure half of the Linux crash reporter (src/crash_report_util.h: the text builder, the log timestamp, the /proc/self/maps parser, the ELF
# symbol lookup and the stack rebuilt from the registers) has a check that needs no game, no SDK and no Linux (it builds its ELF files in memory):
#   cmake --build <build dir> --target larecomp_crash_report_test, then run <build dir>/larecomp_crash_report_test (exit 0 = passed).
# Given the path of a real ELF file and the name of a function in it, it also looks that function up as the reporter would.
add_executable(larecomp_crash_report_test EXCLUDE_FROM_ALL src/crash_report_test.cpp)
target_include_directories(larecomp_crash_report_test PRIVATE src)
target_compile_features(larecomp_crash_report_test PRIVATE cxx_std_20)
# The memory line's /proc parsing and timing (no game, no SDK).
add_executable(larecomp_memory_line_test EXCLUDE_FROM_ALL src/memory_line_test.cpp)
target_compile_features(larecomp_memory_line_test PRIVATE cxx_std_20)
add_executable(larecomp_cocoa_window_test EXCLUDE_FROM_ALL src/gpu/cocoa_window_test.cpp)
target_link_libraries(larecomp_cocoa_window_test PRIVATE rex::sdk)
add_executable(larecomp_backend_choice_test EXCLUDE_FROM_ALL src/gpu/backend_choice_test.cpp)
add_executable(larecomp_compat_switches_test EXCLUDE_FROM_ALL src/gpu/compat_switches_test.cpp)
target_include_directories(larecomp_compat_switches_test PRIVATE thirdparty/plume)
target_compile_features(larecomp_compat_switches_test PRIVATE cxx_std_20)
# The photo album's rules (src/mc_engine/hooks/photo_album_rules.h: which slot is empty and when the preview picture is wiped) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_photo_album_rules_test, then run <build dir>/larecomp_photo_album_rules_test (exit 0 = passed).
add_executable(larecomp_photo_album_rules_test EXCLUDE_FROM_ALL src/mc_engine/hooks/photo_album_rules_test.cpp)
target_include_directories(larecomp_photo_album_rules_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_photo_album_rules_test PRIVATE cxx_std_20)
# Where the exported photos go, on all three systems (no game, no SDK).
add_executable(larecomp_photo_folder_test EXCLUDE_FROM_ALL src/mc_engine/hooks/photo_folder_test.cpp)
target_compile_features(larecomp_photo_folder_test PRIVATE cxx_std_20)
# Wire format and delivery rules of the lobby chat (no game, no SDK, no network).
add_executable(larecomp_session_address_test EXCLUDE_FROM_ALL src/mc_engine/online/session_address_test.cpp)
add_executable(larecomp_room_leader_test EXCLUDE_FROM_ALL src/mc_engine/online/room_leader_test.cpp)
target_compile_features(larecomp_room_leader_test PRIVATE cxx_std_20)
add_executable(larecomp_join_answer_test EXCLUDE_FROM_ALL src/mc_engine/online/join_answer_test.cpp)
target_compile_features(larecomp_join_answer_test PRIVATE cxx_std_20)
# Votes to kick: who may call one, when it passes, who is kept out (no game, no SDK, no network).
add_executable(larecomp_vote_kick_test EXCLUDE_FROM_ALL src/mc_engine/online/relay_server/vote_kick_test.cpp)
target_compile_features(larecomp_vote_kick_test PRIVATE cxx_std_20)
add_executable(larecomp_chat_protocol_test EXCLUDE_FROM_ALL src/mc_engine/online/chat/chat_protocol_test.cpp)
target_compile_features(larecomp_chat_protocol_test PRIVATE cxx_std_20)
# Where the chat box goes on the screen, and its text rules.
add_executable(larecomp_chat_layout_test EXCLUDE_FROM_ALL src/mc_engine/online/chat/chat_layout_test.cpp)
target_compile_features(larecomp_chat_layout_test PRIVATE cxx_std_20)
add_executable(larecomp_hud_track_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/hud_track_test.cpp
    src/mc_engine/cinematic/hud_track.cpp)
target_include_directories(larecomp_hud_track_test PRIVATE src src/mc_engine/cinematic)
# Friends: the player's list against the relay's rules (no game, no SDK, no network).
add_executable(larecomp_friends_test EXCLUDE_FROM_ALL
    src/mc_engine/online/friends/friends_test.cpp thirdparty/monocypher/monocypher.c)
target_compile_features(larecomp_friends_test PRIVATE cxx_std_20)
# Whose card a number from the game opens, and the warning under a name nobody checked (friends/card_choice.h).
add_executable(larecomp_card_choice_test EXCLUDE_FROM_ALL src/mc_engine/online/friends/card_choice_test.cpp
    thirdparty/monocypher/monocypher.c)
target_compile_features(larecomp_card_choice_test PRIVATE cxx_std_20)
# Achievements the save says are earned and the file lacks (gameplay/achievement_awards_core.h).
add_executable(larecomp_achievement_awards_test EXCLUDE_FROM_ALL src/mc_engine/gameplay/achievement_awards_test.cpp)
target_compile_features(larecomp_achievement_awards_test PRIVATE cxx_std_20)
# The online window's key closing it (ui/close_key_latch.h).
add_executable(larecomp_close_key_latch_test EXCLUDE_FROM_ALL src/mc_engine/ui/close_key_latch_test.cpp)
target_compile_features(larecomp_close_key_latch_test PRIVATE cxx_std_20)
# When the identity worker asks the relay again, after a normal lease and after a relay restart.
add_executable(larecomp_identity_schedule_test EXCLUDE_FROM_ALL src/mc_engine/online/identity/identity_schedule_test.cpp)
target_compile_features(larecomp_identity_schedule_test PRIVATE cxx_std_20)
# What "Recover" does with a typed code, and the words for each answer.
add_executable(larecomp_identity_recover_field_test EXCLUDE_FROM_ALL src/mc_engine/online/identity/recover_field_test.cpp thirdparty/monocypher/monocypher.c)
target_compile_features(larecomp_identity_recover_field_test PRIVATE cxx_std_20)
if(WIN32)
    target_link_libraries(larecomp_identity_recover_field_test PRIVATE advapi32)
endif()
# Dates from the friends list and the identity server, including ones that cannot be converted.
add_executable(larecomp_local_date_test EXCLUDE_FROM_ALL src/mc_engine/online/local_date_test.cpp)
target_compile_features(larecomp_local_date_test PRIVATE cxx_std_20)
# The roof the player's own car kept from online (src/mc_engine/gameplay/own_hardtop_rules.h).
#   cmake --build <build dir> --target larecomp_own_hardtop_test, then run <build dir>/larecomp_own_hardtop_test (exit 0 = passed).
add_executable(larecomp_own_hardtop_test EXCLUDE_FROM_ALL src/mc_engine/gameplay/own_hardtop_rules_test.cpp)
target_compile_features(larecomp_own_hardtop_test PRIVATE cxx_std_20)
# The garage's TIRE OFFSET moves a wheel away from the car at every steering angle (src/mc_engine/gameplay/wheel_shift.h, no game).
add_executable(larecomp_wheel_shift_test EXCLUDE_FROM_ALL src/mc_engine/gameplay/wheel_shift_test.cpp)
target_compile_features(larecomp_wheel_shift_test PRIVATE cxx_std_20)
# A file the game cannot unpack (src/mc_engine/hooks/damaged_file_core.h): a damaged stream the test builds itself is noticed, and the
# file and the mod behind its bytes are found.
#   cmake --build <build dir> --target larecomp_damaged_file_test, then run <build dir>/larecomp_damaged_file_test (exit 0 = passed).
add_executable(larecomp_test_drive_test EXCLUDE_FROM_ALL
    src/mc_engine/modloader/test_drive_test.cpp
    src/mc_engine/modloader/rpf3.cpp
    src/mc_engine/modloader/aes256.cpp
    src/mc_engine/modloader/texture.cpp)
target_compile_features(larecomp_test_drive_test PRIVATE cxx_std_20)

add_executable(larecomp_damaged_file_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/damaged_file_test.cpp
    src/mc_engine/modloader/rpf3.cpp
    src/mc_engine/modloader/aes256.cpp
    src/mc_engine/modloader/texture.cpp)
target_compile_features(larecomp_damaged_file_test PRIVATE cxx_std_20)
target_include_directories(larecomp_damaged_file_test PRIVATE src/mc_engine/hooks src/mc_engine/modloader)

# A file read that failed once must not stop the frames (src/mc_engine/hooks/read_retry.h).
#   cmake --build <build dir> --target larecomp_read_retry_test, then run <build dir>/larecomp_read_retry_test (exit 0 = passed).
add_executable(larecomp_pump_wake_test EXCLUDE_FROM_ALL src/mc_engine/hooks/pump_wake_test.cpp)
target_compile_features(larecomp_pump_wake_test PRIVATE cxx_std_20)

add_executable(larecomp_read_retry_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/read_retry_test.cpp src/mc_engine/hooks/archive_read.cpp)
target_compile_definitions(larecomp_read_retry_test PRIVATE LARECOMP_ARCHIVE_TEST)
target_compile_features(larecomp_read_retry_test PRIVATE cxx_std_20)
target_include_directories(larecomp_read_retry_test PRIVATE src)

# What the mod loader's picture decoder accepts and refuses (no game, no SDK).
add_executable(larecomp_picture_decode_test EXCLUDE_FROM_ALL
    src/mc_engine/modloader/picture_decode_test.cpp
    src/mc_engine/modloader/texture.cpp)
target_compile_features(larecomp_picture_decode_test PRIVATE cxx_std_20)
target_include_directories(larecomp_picture_decode_test PRIVATE src/mc_engine/modloader)

# The one-session mod policy has a host test.
add_executable(larecomp_mod_session_test EXCLUDE_FROM_ALL src/mc_engine/modloader/mod_session_test.cpp)
target_compile_features(larecomp_mod_session_test PRIVATE cxx_std_20)
target_include_directories(larecomp_mod_session_test PRIVATE src)

# The rules for a mod name or file path a server sends (src/mc_engine/modloader/modsbrowser/mod_path_rules.h) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_mod_path_rules_test, then run <build dir>/larecomp_mod_path_rules_test (exit 0 = passed).
add_executable(larecomp_mod_path_rules_test EXCLUDE_FROM_ALL
    src/mc_engine/modloader/modsbrowser/mod_path_rules_test.cpp)
target_include_directories(larecomp_mod_path_rules_test PRIVATE src/mc_engine/modloader/modsbrowser)
# The mod download itself (mod_download.cpp) against a server on 127.0.0.1 that fails in each way a connection can:
#   cmake --build <build dir> --target larecomp_mod_download_test, then run <build dir>/larecomp_mod_download_test (exit 0 = passed).
add_executable(larecomp_mod_download_test EXCLUDE_FROM_ALL
    src/mc_engine/modloader/modsbrowser/mod_download_test.cpp
    src/mc_engine/modloader/modsbrowser/mod_download.cpp)
target_compile_features(larecomp_mod_download_test PRIVATE cxx_std_23)
target_include_directories(larecomp_mod_download_test PRIVATE
    src/mc_engine/modloader/modsbrowser/test_stubs
    src/mc_engine/online/identity/test/stubs
    src)
if(WIN32)
    target_link_libraries(larecomp_mod_download_test PRIVATE ws2_32)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(larecomp_mod_download_test PRIVATE Threads::Threads)
endif()
# The mod rig's expressions, smoothing and bone math (src/mc_engine/modloader/features/mod_rig_rules.h) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_mod_rig_rules_test, then run <build dir>/larecomp_mod_rig_rules_test (exit 0 = passed).
add_executable(larecomp_mod_rig_rules_test EXCLUDE_FROM_ALL
    src/mc_engine/modloader/features/mod_rig_rules_test.cpp)
target_include_directories(larecomp_mod_rig_rules_test PRIVATE src/mc_engine/modloader/features)
target_compile_features(larecomp_mod_rig_rules_test PRIVATE cxx_std_23)
# The garage list's sort orders (src/mc_engine/hooks/vehicle_sort_rules.h) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_vehicle_sort_rules_test, then run <build dir>/larecomp_vehicle_sort_rules_test (exit 0 = passed).
add_executable(larecomp_vehicle_sort_rules_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/vehicle_sort_rules_test.cpp)
target_compile_features(larecomp_vehicle_sort_rules_test PRIVATE cxx_std_20)

# The vinyl layer list's empty row (src/mc_engine/hooks/vinyl_blank_row.h) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_vinyl_blank_row_test, then run <build dir>/larecomp_vinyl_blank_row_test (exit 0 = passed).
add_executable(larecomp_vinyl_blank_row_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/vinyl_blank_row_test.cpp)
target_compile_features(larecomp_vinyl_blank_row_test PRIVATE cxx_std_20)

# The list of saves (src/profile/larecomp_profile_store.h), with folders it cannot read or name, has a check that needs no game:
#   cmake --build <build dir> --target larecomp_profile_store_test, then run <build dir>/larecomp_profile_store_test (exit 0 = passed).
add_executable(larecomp_profile_store_test EXCLUDE_FROM_ALL
    src/profile/larecomp_profile_store_test.cpp
    src/profile/larecomp_profile_store.cpp)
target_compile_features(larecomp_profile_store_test PRIVATE cxx_std_20)

# The copy of a save made before owned cars of missing models are dropped (src/mc_engine/hooks/save_keep.h) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_save_keep_test, then run <build dir>/larecomp_save_keep_test (exit 0 = passed).
add_executable(larecomp_save_keep_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/save_keep_test.cpp)
target_include_directories(larecomp_save_keep_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_save_keep_test PRIVATE cxx_std_20)

# The song entries taken out of the saved stats (src/mc_engine/hooks/song_stats.h) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_song_stats_test, then run <build dir>/larecomp_song_stats_test (exit 0 = passed).
add_executable(larecomp_song_stats_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/song_stats_test.cpp)
target_include_directories(larecomp_song_stats_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_song_stats_test PRIVATE cxx_std_20)

# The rules of the string table bridge (src/mc_engine/menus/string_table_rules.h: the guest maps, which replacements are safe) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_string_table_rules_test, then run <build dir>/larecomp_string_table_rules_test (exit 0 = passed).
add_executable(larecomp_string_table_rules_test EXCLUDE_FROM_ALL
    src/mc_engine/menus/string_table_rules_test.cpp)
target_include_directories(larecomp_string_table_rules_test PRIVATE src/mc_engine/menus)
# Files with the same bytes are stored once in the mod archive (src/mc_engine/modloader/rpf3.h), a check that needs no game.
add_executable(larecomp_rpf3_share_test EXCLUDE_FROM_ALL
    src/mc_engine/modloader/rpf3_share_test.cpp
    src/mc_engine/modloader/rpf3.cpp
    src/mc_engine/modloader/aes256.cpp
    src/mc_engine/modloader/texture.cpp)
target_compile_features(larecomp_rpf3_share_test PRIVATE cxx_std_20)
target_include_directories(larecomp_rpf3_share_test PRIVATE src src/mc_engine/modloader)
# The merges of files that downloadable content and a mod both ship (src/mc_engine/modloader/content_merge.h) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_content_merge_test, then run <build dir>/larecomp_content_merge_test (exit 0 = passed).
add_executable(larecomp_content_merge_test EXCLUDE_FROM_ALL
    src/mc_engine/modloader/content_merge_test.cpp
    src/mc_engine/modloader/content_merge.cpp)
target_include_directories(larecomp_content_merge_test PRIVATE src/mc_engine/modloader)
target_compile_features(larecomp_content_merge_test PRIVATE cxx_std_23)
# Putting two mods' audio databases together (src/mc_engine/music/audio_dat.h: game.dat and sounds.dat, record by record) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_audio_dat_test, then run <build dir>/larecomp_audio_dat_test (exit 0 = passed).
add_executable(larecomp_audio_dat_test EXCLUDE_FROM_ALL
    src/mc_engine/music/audio_dat_test.cpp
    src/mc_engine/music/audio_dat.cpp)
target_include_directories(larecomp_audio_dat_test PRIVATE src)
target_compile_features(larecomp_audio_dat_test PRIVATE cxx_std_20)
# The modloader rules that need no game (src/mc_engine/modloader/mod_rules.h):
#   cmake --build <build dir> --target larecomp_mod_rules_test, then run <build dir>/larecomp_mod_rules_test (exit 0 = passed).
add_executable(larecomp_mod_rules_test EXCLUDE_FROM_ALL
    src/mc_engine/modloader/mod_rules_test.cpp
    src/mc_engine/modloader/gltf.cpp
    src/mc_engine/modloader/objmesh.cpp
    src/mc_engine/modloader/rim_shop.cpp)
target_include_directories(larecomp_mod_rules_test PRIVATE src/mc_engine/modloader)
target_compile_features(larecomp_mod_rules_test PRIVATE cxx_std_23)
# The lists the restored GT-R is added to (src/mc_engine/modloader/gtr_lists.h: the roster and the numbered sample lists the game reads) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_gtr_lists_test, then run <build dir>/larecomp_gtr_lists_test (exit 0 = passed).
add_executable(larecomp_gtr_lists_test EXCLUDE_FROM_ALL
    src/mc_engine/modloader/gtr_lists_test.cpp
    src/mc_engine/modloader/gtr_lists.cpp)
target_include_directories(larecomp_gtr_lists_test PRIVATE src/mc_engine/modloader)
target_compile_features(larecomp_gtr_lists_test PRIVATE cxx_std_23)
# The physics a car has online (src/mc_engine/online/stock_physics_rules.h: which values of its file are put back to the game's, and back again) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_stock_physics_rules_test, then run <build dir>/larecomp_stock_physics_rules_test [folder of unpacked .xct files] (exit 0 = passed).
add_executable(larecomp_stock_physics_rules_test EXCLUDE_FROM_ALL
    src/mc_engine/online/stock_physics_rules_test.cpp)
target_include_directories(larecomp_stock_physics_rules_test PRIVATE src/mc_engine/online)
target_compile_features(larecomp_stock_physics_rules_test PRIVATE cxx_std_23)
# Which driving file counts as stock for a car (src/mc_engine/modloader/stock_cars.cpp), against a made up archive:
#   cmake --build <build dir> --target larecomp_stock_cars_test, then run <build dir>/larecomp_stock_cars_test (exit 0 = passed).
add_executable(larecomp_stock_cars_test EXCLUDE_FROM_ALL
    src/mc_engine/modloader/stock_cars_test.cpp src/mc_engine/modloader/stock_cars.cpp)
target_include_directories(larecomp_stock_cars_test PRIVATE src/mc_engine/modloader/stock_cars_test_stubs src)
target_compile_features(larecomp_stock_cars_test PRIVATE cxx_std_23)
# The loader's table of states (src/mc_engine/hooks/statechart_table.h: moved to a larger block when the next state's pointer would not fit) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_statechart_table_test, then run <build dir>/larecomp_statechart_table_test (exit 0 = passed).
add_executable(larecomp_statechart_table_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/statechart_table_test.cpp)
target_include_directories(larecomp_statechart_table_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_statechart_table_test PRIVATE cxx_std_23)
# What the log lines of the state watch read and how often they speak (src/mc_engine/hooks/state_watch.h) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_state_watch_test, then run <build dir>/larecomp_state_watch_test (exit 0 = passed).
add_executable(larecomp_state_watch_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/state_watch_test.cpp)
target_include_directories(larecomp_state_watch_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_state_watch_test PRIVATE cxx_std_23)
# The guard of the game's bound-node test (src/mc_engine/hooks/bound_node_guard.h: which nodes it must not read) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_bound_node_guard_test, then run <build dir>/larecomp_bound_node_guard_test (exit 0 = passed).
add_executable(larecomp_bound_node_guard_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/bound_node_guard_test.cpp)
target_include_directories(larecomp_bound_node_guard_test PRIVATE src/mc_engine/hooks)

add_executable(larecomp_post_clearance_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/post_clearance_test.cpp)
# The guard of the game's small-block pools (src/mc_engine/hooks/small_pool_guard.h), without the game:
#   cmake --build <build dir> --target larecomp_small_pool_guard_test, then run <build dir>/larecomp_small_pool_guard_test (exit 0 = passed).
add_executable(larecomp_small_pool_guard_test EXCLUDE_FROM_ALL src/mc_engine/hooks/small_pool_guard_test.cpp)
target_include_directories(larecomp_small_pool_guard_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_small_pool_guard_test PRIVATE cxx_std_23)
# The guard of a cruising driver's route (src/mc_engine/hooks/brain_route_guard.h), without the game:
#   cmake --build <build dir> --target larecomp_brain_route_guard_test, then run <build dir>/larecomp_brain_route_guard_test (exit 0 = passed).
add_executable(larecomp_brain_route_guard_test EXCLUDE_FROM_ALL src/mc_engine/hooks/brain_route_guard_test.cpp)
target_include_directories(larecomp_brain_route_guard_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_brain_route_guard_test PRIVATE cxx_std_23)
# The guard of a car model's name (src/mc_engine/hooks/car_model_name_guard.h), without the game:
#   cmake --build <build dir> --target larecomp_car_model_name_guard_test, then run <build dir>/larecomp_car_model_name_guard_test (exit 0 = passed).
add_executable(larecomp_car_model_name_guard_test EXCLUDE_FROM_ALL src/mc_engine/hooks/car_model_name_guard_test.cpp)
target_include_directories(larecomp_car_model_name_guard_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_car_model_name_guard_test PRIVATE cxx_std_23)
# The guard of the textures a car model's pack releases (src/mc_engine/hooks/car_pack_guard.h), without the game:
#   cmake --build <build dir> --target larecomp_car_pack_guard_test, then run <build dir>/larecomp_car_pack_guard_test (exit 0 = passed).
add_executable(larecomp_car_pack_guard_test EXCLUDE_FROM_ALL src/mc_engine/hooks/car_pack_guard_test.cpp)
target_include_directories(larecomp_car_pack_guard_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_car_pack_guard_test PRIVATE cxx_std_23)
# The guard of a streamed model's destructor (src/mc_engine/hooks/drawable_guard.h), without the game:
#   cmake --build <build dir> --target larecomp_drawable_guard_test, then run <build dir>/larecomp_drawable_guard_test (exit 0 = passed).
add_executable(larecomp_drawable_guard_test EXCLUDE_FROM_ALL src/mc_engine/hooks/drawable_guard_test.cpp)
target_include_directories(larecomp_drawable_guard_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_drawable_guard_test PRIVATE cxx_std_23)
# The guard of a texture filled from a picture without pixels (src/mc_engine/hooks/picture_copy_guard.h), without the game:
#   cmake --build <build dir> --target larecomp_picture_copy_guard_test, then run <build dir>/larecomp_picture_copy_guard_test (exit 0 = passed).
add_executable(larecomp_picture_copy_guard_test EXCLUDE_FROM_ALL src/mc_engine/hooks/picture_copy_guard_test.cpp)
target_include_directories(larecomp_picture_copy_guard_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_picture_copy_guard_test PRIVATE cxx_std_23)
# The guard of the sound a pursuit plays from its lead police car (src/mc_engine/hooks/police_sound_guard.h) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_police_sound_guard_test, then run <build dir>/larecomp_police_sound_guard_test (exit 0 = passed).
add_executable(larecomp_police_sound_guard_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/police_sound_guard_test.cpp)
target_include_directories(larecomp_police_sound_guard_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_police_sound_guard_test PRIVATE cxx_std_20)
# The guard of the driver draw's shader variable calls (src/mc_engine/hooks/shader_var_guard.h), without the game:
#   cmake --build <build dir> --target larecomp_shader_var_guard_test, then run <build dir>/larecomp_shader_var_guard_test (exit 0 = passed).
add_executable(larecomp_shader_var_guard_test EXCLUDE_FROM_ALL src/mc_engine/hooks/shader_var_guard_test.cpp)
target_include_directories(larecomp_shader_var_guard_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_shader_var_guard_test PRIVATE cxx_std_23)
# Which swaps of an animation node the game makes are logged (src/mc_engine/hooks/anim_node_check.h), without the game:
#   cmake --build <build dir> --target larecomp_anim_node_check_test, then run <build dir>/larecomp_anim_node_check_test (exit 0 = passed).
add_executable(larecomp_anim_node_check_test EXCLUDE_FROM_ALL src/mc_engine/hooks/anim_node_check_test.cpp)
target_include_directories(larecomp_anim_node_check_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_anim_node_check_test PRIVATE cxx_std_23)
# Which streaming requests are set aside while the streaming heap is full (src/mc_engine/hooks/stream_queue.h), without the game:
#   cmake --build <build dir> --target larecomp_stream_queue_test, then run <build dir>/larecomp_stream_queue_test (exit 0 = passed).
add_executable(larecomp_stream_queue_test EXCLUDE_FROM_ALL src/mc_engine/hooks/stream_queue_test.cpp)
target_include_directories(larecomp_stream_queue_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_stream_queue_test PRIVATE cxx_std_20)
# The native versions of the game's helper functions (hooks/host_helpers.h) against reference models, on random inputs (exit 0 = passed):
#   cmake --build <build dir> --target larecomp_host_helpers_test, then run <build dir>/larecomp_host_helpers_test.
# With the game's recompiled functions as the oracle (tools/host_helpers_extract.py writes hh_originals.inc from a generated folder; that file is the
# game's code and never goes into a commit), compile the same file by hand with -DHH_WITH_ORIGINALS -I <folder of hh_originals.inc> and the SDK's include
# folder (the header of host_helpers_test.cpp has the command line).
add_executable(larecomp_host_helpers_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/host_helpers_test.cpp)
target_include_directories(larecomp_host_helpers_test PRIVATE src src/mc_engine/hooks)
# The clock that carries its fraction of a millisecond (timer_carry.h) and the record a replay is checked against (replay_check_rules.h) need no game:
#   cmake --build <build dir> --target larecomp_timer_carry_test larecomp_replay_check_test, then run them (exit 0 = passed).
add_executable(larecomp_timer_carry_test EXCLUDE_FROM_ALL src/mc_engine/hooks/timer_carry_test.cpp)
add_executable(larecomp_axle_test EXCLUDE_FROM_ALL src/mc_engine/hooks/axle_test.cpp)
target_compile_features(larecomp_axle_test PRIVATE cxx_std_20)
add_executable(larecomp_tire_deflection_test EXCLUDE_FROM_ALL src/mc_engine/hooks/tire_deflection_test.cpp)
target_compile_features(larecomp_tire_deflection_test PRIVATE cxx_std_20)
add_executable(larecomp_replay_check_test EXCLUDE_FROM_ALL src/mc_engine/hooks/replay_check_test.cpp)
target_compile_features(larecomp_timer_carry_test PRIVATE cxx_std_20)
target_compile_features(larecomp_replay_check_test PRIVATE cxx_std_20)
# The rate of the police dots' flash (map_blink.h) likewise: build larecomp_map_blink_test and run it.
add_executable(larecomp_map_blink_test EXCLUDE_FROM_ALL src/mc_engine/hooks/map_blink_test.cpp)
target_compile_features(larecomp_map_blink_test PRIVATE cxx_std_20)
# The lengths of UI transitions (transition_time.h) likewise: build larecomp_transition_time_test and run it.
add_executable(larecomp_transition_time_test EXCLUDE_FROM_ALL src/mc_engine/hooks/transition_time_test.cpp)
target_compile_features(larecomp_transition_time_test PRIVATE cxx_std_20)
# The native versions of the Race Line's two hottest functions (hooks/race_line_native.h) against reference checks (exit 0 = passed):
#   cmake --build <build dir> --target larecomp_race_line_test, then run <build dir>/larecomp_race_line_test.
# This target runs the reference checks without game codegen. For the comparisons against the recompiled functions and the path twins,
# see the manual build command in race_line_test.cpp.
add_executable(larecomp_race_line_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/race_line_test.cpp)
target_include_directories(larecomp_race_line_test PRIVATE src/mc_engine/hooks)
# How often the guest's fence poll gives up its time slice (src/mc_engine/hooks/fence_spin.h, the rule both OSes share) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_fence_spin_test, then run <build dir>/larecomp_fence_spin_test (exit 0 = passed).
add_executable(larecomp_fence_spin_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/fence_spin_test.cpp)
target_include_directories(larecomp_fence_spin_test PRIVATE src/mc_engine/hooks)
add_executable(larecomp_physics_poll_test EXCLUDE_FROM_ALL src/mc_engine/hooks/physics_poll_test.cpp)
target_compile_features(larecomp_physics_poll_test PRIVATE cxx_std_20)
# The native LZX decoder (src/mc_engine/hooks/lzx_stream.h) has a check that needs no game: it builds verbatim-block streams whose matches reach almost a window back
# (the source then wraps to just ahead of the write position and overlaps it: ASan memcpy-param-overlap, fixed with memmove) and compares every frame with a byte-by-byte
# reference (exit 0 = passed). A plain build cannot see that overlap; build it with -fsanitize=address (the header of lzx_stream_test.cpp has the command line):
#   cmake --build <build dir> --target larecomp_lzx_stream_test, then run <build dir>/larecomp_lzx_stream_test.
add_executable(larecomp_lzx_stream_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/lzx_stream_test.cpp)
target_include_directories(larecomp_lzx_stream_test PRIVATE src/mc_engine/hooks)
# The names of our threads on Linux, which keeps 15 bytes of one (src/os/thread_name.h) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_thread_name_test, then run <build dir>/larecomp_thread_name_test (exit 0 = passed).
add_executable(larecomp_thread_name_test EXCLUDE_FROM_ALL
    src/os/thread_name_test.cpp)
target_include_directories(larecomp_thread_name_test PRIVATE src)
# The fade of a released particle effect (src/mc_engine/hooks/effect_fade.h: the closed checkpoint's smoke held to the console's decay per second) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_effect_fade_test, then run <build dir>/larecomp_effect_fade_test (exit 0 = passed).
add_executable(larecomp_effect_fade_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/effect_fade_test.cpp)
target_include_directories(larecomp_effect_fade_test PRIVATE src/mc_engine/hooks)
# The Vinyl Editor and colour-picker analog input held to the console's 30 Hz rate
# (src/mc_engine/hooks/livery_input.h: the frame-time scale, its long-frame clamp and the integer colour step
# accumulator) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_livery_input_test, then run <build dir>/larecomp_livery_input_test (exit 0 = passed).
add_executable(larecomp_livery_input_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/livery_input_test.cpp)
target_include_directories(larecomp_livery_input_test PRIVATE src/mc_engine/hooks)
# The neon underglow's pulse held on the console's 30 Hz clock (src/mc_engine/hooks/neon_pulse.h: the formula of the game's sub_82353E38, the held clock, the same wave at every frame rate) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_neon_pulse_test, then run <build dir>/larecomp_neon_pulse_test (exit 0 = passed).
add_executable(larecomp_neon_pulse_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/neon_pulse_test.cpp)
target_include_directories(larecomp_neon_pulse_test PRIVATE src/mc_engine/hooks)

# Out-of-range neon colour/intensity limiter (src/mc_engine/hooks/neon_limit.h):
#   cmake --build <build dir> --target larecomp_neon_limit_test, then run <build dir>/larecomp_neon_limit_test.
add_executable(larecomp_neon_limit_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/neon_limit_test.cpp)
target_include_directories(larecomp_neon_limit_test PRIVATE src/mc_engine/hooks)

# Non-finite / out-of-range window and lamp tint limiter (src/mc_engine/hooks/window_tint_limit.h):
#   cmake --build <build dir> --target larecomp_window_tint_limit_test, then run <build dir>/larecomp_window_tint_limit_test.
add_executable(larecomp_window_tint_limit_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/window_tint_limit_test.cpp)
target_include_directories(larecomp_window_tint_limit_test PRIVATE src/mc_engine/hooks)

# The water buoyancy sample grid (src/mc_engine/hooks/water_grid.h: the 64 points sub_82562AB0 builds from the car's bound box, and the boxes that are refused) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_water_grid_test, then run <build dir>/larecomp_water_grid_test (exit 0 = passed).
add_executable(larecomp_water_grid_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/water_grid_test.cpp)
target_include_directories(larecomp_water_grid_test PRIVATE src/mc_engine/hooks)
# The TIS Modular rims unlock rule (src/mc_engine/hooks/tis_rims_unlock.h): no game, no SDK.
#   cmake --build <build dir> --target larecomp_tis_rims_unlock_test, then run <build dir>/larecomp_tis_rims_unlock_test (exit 0 = passed).
add_executable(larecomp_tis_rims_unlock_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/tis_rims_unlock_test.cpp)
target_include_directories(larecomp_tis_rims_unlock_test PRIVATE src/mc_engine/hooks)
# The race snapshot with more than 8 cars (src/mc_engine/hooks/race_snapshot.h): no game, no SDK.
#   cmake --build <build dir> --target larecomp_race_snapshot_test, then run <build dir>/larecomp_race_snapshot_test (exit 0 = passed).
add_executable(larecomp_race_snapshot_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/race_snapshot_test.cpp)
target_include_directories(larecomp_race_snapshot_test PRIVATE src/mc_engine/hooks)
target_compile_features(larecomp_race_snapshot_test PRIVATE cxx_std_20)
# The title screen's road reflection plane (src/mc_engine/hooks/title_road_plane.h: the probe rays, the ground hits, the plane they give, its follow time and its cut) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_title_road_plane_test, then run <build dir>/larecomp_title_road_plane_test (exit 0 = passed).
add_executable(larecomp_title_road_plane_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/title_road_plane_test.cpp)
target_include_directories(larecomp_title_road_plane_test PRIVATE src/mc_engine/hooks)
# The rules of the rear view mirror's cheap options (src/mc_engine/hooks/rear_view_cheap.h: the far plane, the field of view, the city radius, the racers, the camera cut and the every-Nth-frame cadence) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_rear_view_cheap_test, then run <build dir>/larecomp_rear_view_cheap_test (exit 0 = passed).
add_executable(larecomp_guest_timing_test EXCLUDE_FROM_ALL src/mc_engine/hooks/guest_timing_test.cpp)
target_compile_features(larecomp_guest_timing_test PRIVATE cxx_std_20)

# Skip intro steps the startup movie to the title logo (src/mc_engine/hooks/title_logo_steps.h); a check that needs no game:
#   cmake --build <build dir> --target larecomp_title_logo_steps_test, then run it (exit 0 = passed).
add_executable(larecomp_title_logo_steps_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/title_logo_steps_test.cpp)
target_compile_features(larecomp_title_logo_steps_test PRIVATE cxx_std_20)

# Checks adaptive pacing with a deferred present. Build and run larecomp_frame_pacing_test.
add_executable(larecomp_frame_pacing_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/frame_pacing_test.cpp src/gpu/present_schedule.cpp)
target_include_directories(larecomp_frame_pacing_test PRIVATE src)
target_compile_features(larecomp_frame_pacing_test PRIVATE cxx_std_20)

add_executable(larecomp_performance_card_test EXCLUDE_FROM_ALL
    src/gpu/performance_card_test.cpp src/gpu/performance_card.cpp)
target_compile_features(larecomp_performance_card_test PRIVATE cxx_std_20)

add_executable(larecomp_game_frame_rate_test EXCLUDE_FROM_ALL src/mc_engine/ui/game_frame_rate_test.cpp)
target_compile_features(larecomp_game_frame_rate_test PRIVATE cxx_std_20)

add_executable(larecomp_rear_view_cheap_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/rear_view_cheap_test.cpp)
target_include_directories(larecomp_rear_view_cheap_test PRIVATE src/mc_engine/hooks)
# The guest half of the shared rear view (src/mc_engine/hooks/rear_view_shared.h and src/gpu/mirror_view_link.h, the one link header: the three states of the mirror's phase, the markers' state machine, the mirror camera's
# field and aspect, the cadence, the side mirrors' need rule and the packing of the link's blocks) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_rear_view_shared_test, then run <build dir>/larecomp_rear_view_shared_test (exit 0 = passed).
add_executable(larecomp_rear_view_shared_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/rear_view_shared_test.cpp)
target_include_directories(larecomp_rear_view_shared_test PRIVATE src/mc_engine/hooks src)
# The pure part of the pad reader of the dialogs (src/mc_engine/ui/pad_feed_core.h: merging pads, the dead zone, the back-off of empty
# XInput slots, when SDL's gamepad list is looked at again) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_pad_feed_test, then run <build dir>/larecomp_pad_feed_test (exit 0 = passed).
add_executable(larecomp_pad_feed_test EXCLUDE_FROM_ALL
    src/mc_engine/ui/pad_feed_test.cpp)
target_include_directories(larecomp_pad_feed_test PRIVATE src src/mc_engine/ui)
# Which SDL the exe's own SDL code talks to (src/mc_engine/input/sdl_instance.h: the one-SDL rule, the wheel thread's two gates) and
# that the game does not write SDL_GAMECONTROLLER_IGNORE_DEVICES (it hides devices from the joystick list) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_sdl_instance_test, then run <build dir>/larecomp_sdl_instance_test (exit 0 = passed).
add_executable(larecomp_sdl_instance_test EXCLUDE_FROM_ALL
    src/mc_engine/input/sdl_instance_test.cpp)
target_include_directories(larecomp_sdl_instance_test PRIVATE src src/mc_engine)
target_compile_definitions(larecomp_sdl_instance_test PRIVATE LARECOMP_SHARED_SDL=1 "LARECOMP_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\"")  # as the exe: one SDL here (see larecomp_sdl3 below)
add_executable(larecomp_wheel_ffb_test EXCLUDE_FROM_ALL src/mc_engine/wheel/wheel_ffb_test.cpp)  # the direction of a force, and what the player is told
add_executable(larecomp_wheel_use_test EXCLUDE_FROM_ALL src/mc_engine/wheel/wheel_use_test.cpp)  # when a plugged-in wheel counts
add_executable(larecomp_wheel_multi_test EXCLUDE_FROM_ALL src/mc_engine/wheel/wheel_multi_test.cpp)  # pedals and buttons on their own devices
add_executable(larecomp_wheel_setup_test EXCLUDE_FROM_ALL src/mc_engine/wheel/wheel_setup_test.cpp)  # the steps of the wheel setup
add_executable(larecomp_pad_diagnostics_test EXCLUDE_FROM_ALL src/mc_engine/input/pad_diagnostics_test.cpp)
add_executable(larecomp_steering_trace_test EXCLUDE_FROM_ALL src/mc_engine/input/steering_trace_test.cpp)
add_executable(larecomp_steering_feedback_test EXCLUDE_FROM_ALL src/mc_engine/input/steering_feedback_test.cpp)
add_executable(larecomp_pad_response_test EXCLUDE_FROM_ALL src/mc_engine/input/pad_response_test.cpp)  # STEERING and TRIGGER RESPONSE
target_compile_features(larecomp_pad_response_test PRIVATE cxx_std_20)
target_include_directories(larecomp_pad_diagnostics_test PRIVATE src/mc_engine/input)
# The legacy Direct3D 12 native graphics runtime (native_gfx/d3d12, 27.8k lines, plus native_gfx.cpp, geometry.cpp,
# telemetry.cpp, guest/sampler_state.cpp): "no longer offered" since the renderer choice was Plume or XENIA, and it sits on
# headers that are private in rexglue 0.11 (rex/ui/d3d12/*: d3d12_api.h, d3d12_util.h, d3d12_provider.h, d3d12_presenter.h).
# It stays in the tree, untouched, and OFF: Windows is built like Linux, which has always been built without it (the stubs
# in src/compat/linux/linux_stubs.cpp stand in for the observers hooks.cpp feeds it). Turning it ON needs those four headers
# and what they include vendored from the SDK's src/gpu/xenos/host/d3d12, and the rex::Runtime / KernelState / Memory call sites
# of its 34 files ported (about 9 + 3 + 20 sites); nobody has done that.
option(LARECOMP_NATIVE_GFX_LEGACY "Build the legacy Direct3D 12 native graphics runtime (Windows only, not ported to rexglue 0.11)" OFF)
if(NOT WIN32 OR NOT LARECOMP_NATIVE_GFX_LEGACY)
    # The guest-side files Plume shares (native_gfx/guest, nocp, vertex_declaration, ...) stay,
    # with their DXGI enums coming from the Windows SDK or, off Windows, from src/compat/linux.
    set(_larecomp_win_only
        src/native_gfx/native_gfx.cpp
        src/native_gfx/geometry.cpp
        src/native_gfx/telemetry.cpp
        src/native_gfx/guest/sampler_state.cpp)
    foreach(_f IN LISTS LARECOMP_SOURCES)
        if(_f MATCHES "^src/native_gfx/d3d12/")
            list(APPEND _larecomp_win_only "${_f}")
        endif()
    endforeach()
    list(REMOVE_ITEM LARECOMP_SOURCES ${_larecomp_win_only})
    list(APPEND LARECOMP_SOURCES src/compat/linux/linux_stubs.cpp)
    if(NOT WIN32)
        # The generated code and the SDK headers read and write guest memory through
        # typed pointers; clang -O2/-O3 on Linux reorders those accesses (measured: an
        # .fxc parsed to different bytes than on Windows). Aliasing off keeps them in order.
        string(APPEND CMAKE_CXX_FLAGS " -fno-strict-aliasing")
        include_directories(${CMAKE_CURRENT_SOURCE_DIR}/src/compat/linux)
    endif()
endif()
# Capture mode's fixed step, tags, frame gate books, take books and scene clock (src/mc_engine/cinematic/capture_core.h) have a check that
# needs no game:
#   cmake --build <build dir> --target larecomp_capture_test, then run <build dir>/larecomp_capture_test (exit 0 = passed).
add_executable(larecomp_capture_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/capture_core_test.cpp
    src/mc_engine/cinematic/capture_core.cpp)
target_include_directories(larecomp_capture_test PRIVATE src src/mc_engine/cinematic)
# The take folder's names, memory plan, host ring (real threads), take.json and state log rows (src/mc_engine/cinematic/take_folder.h) have a check that
# needs no game (give it a file name and it also writes a sample take.json for scene_run.py's reader):
#   cmake --build <build dir> --target larecomp_take_test, then run <build dir>/larecomp_take_test [sample.json] (exit 0 = passed).
add_executable(larecomp_take_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/take_folder_test.cpp
    src/mc_engine/cinematic/take_folder.cpp
    src/mc_engine/cinematic/capture_core.cpp)
target_include_directories(larecomp_take_test PRIVATE src src/mc_engine/cinematic)
# The record's atomic replacement, including a real Windows reader that denies delete sharing.
add_executable(larecomp_take_file_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/take_file_test.cpp
    src/mc_engine/cinematic/take_file.cpp)
add_executable(larecomp_capture_luma_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/capture_luma_test.cpp)
add_executable(larecomp_capture_overlay_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/capture_overlay_test.cpp)
add_executable(larecomp_capture_visual_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/capture_visual_test.cpp
    src/mc_engine/cinematic/capture_visual.cpp)
add_executable(larecomp_car_model_list_test EXCLUDE_FROM_ALL
    src/native_gfx/guest/car_model_list_test.cpp)
find_package(Threads)
if (Threads_FOUND)
    target_link_libraries(larecomp_car_model_list_test PRIVATE Threads::Threads)
    target_link_libraries(larecomp_capture_visual_test PRIVATE Threads::Threads)
endif()
# A take's sound (src/mc_engine/cinematic/capture_audio_core.h): the samples a number of video frames owns, the mixer frames that cover them, the books of what
# was released, arrived, given up and written, and the WAV file. A check that needs no game:
#   cmake --build <build dir> --target larecomp_capture_audio_test, then run <build dir>/larecomp_capture_audio_test (exit 0 = passed).
add_executable(larecomp_capture_audio_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/capture_audio_test.cpp
    src/mc_engine/cinematic/capture_audio_core.cpp)
target_include_directories(larecomp_capture_audio_test PRIVATE src src/mc_engine/cinematic)
# The take's sound session (capture_audio_core.h: Session against a MixerPort) is checked against a fake mixer with a thread of its own; the test
# includes capture_audio_core.cpp itself: cmake --build <build dir> --target larecomp_capture_audio_session_test, then run it (exit 0 = passed).
add_executable(larecomp_capture_audio_session_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/capture_audio_session_test.cpp)
target_include_directories(larecomp_capture_audio_session_test PRIVATE src src/mc_engine/cinematic)
# The audio tap in front of the output device (src/mc_engine/music/audio_tap.h) has a check that needs no game or SDK:
#   cmake --build <build dir> --target larecomp_audio_tap_test, then run <build dir>/larecomp_audio_tap_test (exit 0 = passed).
add_executable(larecomp_audio_tap_test EXCLUDE_FROM_ALL
    src/mc_engine/music/audio_tap_test.cpp)
target_include_directories(larecomp_audio_tap_test PRIVATE src/mc_engine/music)
find_package(Threads)
if(Threads_FOUND)
    target_link_libraries(larecomp_capture_test PRIVATE Threads::Threads)
    target_link_libraries(larecomp_take_file_test PRIVATE Threads::Threads)
    target_link_libraries(larecomp_capture_audio_test PRIVATE Threads::Threads)
    target_link_libraries(larecomp_capture_audio_session_test PRIVATE Threads::Threads)
    target_link_libraries(larecomp_audio_tap_test PRIVATE Threads::Threads)
endif()
# The state log's pure half (src/mc_engine/cinematic/state_log_core.h: the row, the hashes, the file's place, the bounded queue, the writer)
# has a check that needs no game: cmake --build <build dir> --target larecomp_state_log_test, then run <build dir>/larecomp_state_log_test.
add_executable(larecomp_state_log_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/state_log_test.cpp
    src/mc_engine/cinematic/state_log_core.cpp)
target_include_directories(larecomp_state_log_test PRIVATE src src/mc_engine/cinematic)
find_package(Threads)
if(Threads_FOUND)
    target_link_libraries(larecomp_state_log_test PRIVATE Threads::Threads)
endif()
# The game-running marker's names (src/game_marker_core.h: the key of a program path, the Windows mutex and the Linux/macOS lock file) have a check
# that needs no game. The launcher computes the same names, with the same expected values (Os\GameMarkerName.cs and its tests):
#   cmake --build <build dir> --target larecomp_game_marker_test, then run <build dir>/larecomp_game_marker_test (exit 0 = passed).
add_executable(larecomp_game_marker_test EXCLUDE_FROM_ALL
    src/game_marker_test.cpp)
target_include_directories(larecomp_game_marker_test PRIVATE src)

# Restart token parsing and process wait results.
#   cmake --build <build dir> --target larecomp_restart_handoff_test, then run <build dir>/larecomp_restart_handoff_test (exit 0 = passed).
if(WIN32)
    add_executable(larecomp_restart_handoff_test EXCLUDE_FROM_ALL
        src/mc_engine/core/restart_handoff_test.cpp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE)
    add_executable(larecomp_restart_handoff_test EXCLUDE_FROM_ALL
        src/mc_engine/core/restart_handoff_linux_test.cpp)
endif()

# The tables the game dumps for the launcher (src/mc_engine/online/online_tables_core.h: the stats views of the XVC2 resource, the session property
# names, the JSON file) have a check that needs no game; an argument names a file to write the sample JSON to:
#   cmake --build <build dir> --target larecomp_online_tables_test, then run <build dir>/larecomp_online_tables_test [sample.json] (exit 0 = passed).
add_executable(larecomp_online_tables_test EXCLUDE_FROM_ALL
    src/mc_engine/online/online_tables_test.cpp
    src/mc_engine/online/online_tables_core.cpp)
target_include_directories(larecomp_online_tables_test PRIVATE src/mc_engine/online)
if(WIN32)
    target_compile_definitions(larecomp_online_tables_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# The launcher's run ID is consumed and validated without starting the game.
add_executable(larecomp_run_id_test EXCLUDE_FROM_ALL src/run_id_test.cpp)
target_include_directories(larecomp_run_id_test PRIVATE src)
if(WIN32)
    target_compile_definitions(larecomp_run_id_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# The switch that skips the crash box for a test run (src/crash_options.h: LARECOMP_NO_CRASH_DIALOG, the exit status) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_crash_options_test, then run <build dir>/larecomp_crash_options_test (exit 0 = passed).
add_executable(larecomp_crash_options_test EXCLUDE_FROM_ALL
    src/crash_options_test.cpp)
target_include_directories(larecomp_crash_options_test PRIVATE src)
if(WIN32)
    target_compile_definitions(larecomp_crash_options_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# The history of loaded and unloaded modules that a crash report reads for an address no module covers (src/crash_module_ring.h) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_crash_module_ring_test, then run <build dir>/larecomp_crash_module_ring_test (exit 0 = passed).
add_executable(larecomp_crash_module_ring_test EXCLUDE_FROM_ALL
    src/crash_module_ring_test.cpp)
target_include_directories(larecomp_crash_module_ring_test PRIVATE src)
if(WIN32)
    target_compile_definitions(larecomp_crash_module_ring_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# The names of larecomp.exe's own functions in a crash report (src/crash_symtab.h, crash_symtab_build.h: the file the build writes and the lookup the
# crash handler makes) have a check that needs no game: a small PE image made by hand, the file made from it, the lookups, and every spoiled file the
# handler must survive:
#   cmake --build <build dir> --target larecomp_crash_symtab_test, then run <build dir>/larecomp_crash_symtab_test (exit 0 = passed).
add_executable(larecomp_crash_symtab_test EXCLUDE_FROM_ALL
    src/crash_symtab_test.cpp)
target_include_directories(larecomp_crash_symtab_test PRIVATE src)

# Which source names an address of a crash report (src/crash_names.h: the names file, "<no symbol>", or dbghelp) and the arithmetic of a named frame have a check that
# needs no game; on Windows it also reads a real temporary file through the positioned read the crash handler uses:
#   cmake --build <build dir> --target larecomp_crash_names_test, then run <build dir>/larecomp_crash_names_test (exit 0 = passed).
add_executable(larecomp_crash_names_test EXCLUDE_FROM_ALL
    src/crash_names_test.cpp)
target_include_directories(larecomp_crash_names_test PRIVATE src)

# Who answers SIGABRT once the runtime has put its own handler over the crash logger's (src/crash_abort_chain.h) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_crash_abort_chain_test, then run <build dir>/larecomp_crash_abort_chain_test (exit 0 = passed).
add_executable(larecomp_crash_abort_chain_test EXCLUDE_FROM_ALL
    src/crash_abort_chain_test.cpp)
target_include_directories(larecomp_crash_abort_chain_test PRIVATE src)

# The guest's call chain a crash report writes on a guest thread (src/crash_guest_stack.h: the frames read from the stack pointer, the function
# that holds an address) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_crash_guest_stack_test, then run <build dir>/larecomp_crash_guest_stack_test (exit 0 = passed).
add_executable(larecomp_crash_guest_stack_test EXCLUDE_FROM_ALL
    src/crash_guest_stack_test.cpp)
target_include_directories(larecomp_crash_guest_stack_test PRIVATE src)

# The limits on the time a crash report may take (src/crash_bounded.h) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_crash_bounded_test, then run <build dir>/larecomp_crash_bounded_test (exit 0 = passed).
add_executable(larecomp_crash_bounded_test EXCLUDE_FROM_ALL
    src/crash_bounded_test.cpp)
target_include_directories(larecomp_crash_bounded_test PRIVATE src)
find_package(Threads)
if (Threads_FOUND)
    target_link_libraries(larecomp_crash_bounded_test PRIVATE Threads::Threads)
endif()

# The log's "Title memory" line (src/title_memory.h: when a line is due, how the numbers are written, what a crash report reads before the
# first sample) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_title_memory_test, then run <build dir>/larecomp_title_memory_test (exit 0 = passed).
add_executable(larecomp_title_memory_test EXCLUDE_FROM_ALL
    src/title_memory_test.cpp)
target_include_directories(larecomp_title_memory_test PRIVATE src)

# The line a crash report repeats from the game's own fatal-error routine (src/rage_fatal_note.h: what is kept, how it is written, how a pointer
# the game's allocator does not own is described) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_rage_fatal_note_test, then run <build dir>/larecomp_rage_fatal_note_test (exit 0 = passed).
add_executable(larecomp_rage_fatal_note_test EXCLUDE_FROM_ALL
    src/rage_fatal_note_test.cpp)
target_include_directories(larecomp_rage_fatal_note_test PRIVATE src)
find_package(Threads)
if(Threads_FOUND)
    target_link_libraries(larecomp_rage_fatal_note_test PRIVATE Threads::Threads)
endif()

# The Linux crash reporter's handling of a trap, and of the line that repeats what the game's fatal-error routine said (src/crash_report_trap_test.cpp:
# a child process dies of a trap, an abort and a fault, and the log it wrote is read). Needs nothing of the game:
#   cmake --build <build dir> --target larecomp_crash_report_trap_test, then run <build dir>/larecomp_crash_report_trap_test (exit 0 = passed).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(larecomp_crash_report_trap_test EXCLUDE_FROM_ALL src/crash_report_trap_test.cpp)
    target_include_directories(larecomp_crash_report_trap_test PRIVATE src)
    target_compile_features(larecomp_crash_report_trap_test PRIVATE cxx_std_20)
    if(Threads_FOUND)
        target_link_libraries(larecomp_crash_report_trap_test PRIVATE Threads::Threads)
    endif()
endif()

# Which driver helper DLLs the loader's notification keeps mapped (src/driver_module_pin.h) has a check that needs no game and no driver:
#   cmake --build <build dir> --target larecomp_driver_module_pin_test, then run <build dir>/larecomp_driver_module_pin_test (exit 0 = passed).
add_executable(larecomp_driver_module_pin_test EXCLUDE_FROM_ALL
    src/driver_module_pin_test.cpp)
target_include_directories(larecomp_driver_module_pin_test PRIVATE src)
if(WIN32)
    target_compile_definitions(larecomp_driver_module_pin_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# The modloader's folder lookups that ignore the case of a name (src/mc_engine/modloader/mod_paths.h; ModRootDir and IsReservedModFolder use them) have a
# check that needs no game. On a Linux file system it also checks the spellings a Windows-made mod has ("Rims", "Mods"):
#   cmake --build <build dir> --target larecomp_mod_paths_test, then run <build dir>/larecomp_mod_paths_test (exit 0 = passed).
add_executable(larecomp_mod_paths_test EXCLUDE_FROM_ALL
    src/mc_engine/modloader/mod_paths_test.cpp)

# Which installed content folders the game is handed (src/mc_engine/modloader/dlc_packages.h) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_dlc_packages_test, then run <build dir>/larecomp_dlc_packages_test (exit 0 = passed).
add_executable(larecomp_dlc_packages_test EXCLUDE_FROM_ALL
    src/mc_engine/modloader/dlc_packages_test.cpp)

# How custom songs are split over the music archives (src/mc_engine/music/archive_split.h) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_archive_split_test, then run <build dir>/larecomp_archive_split_test (exit 0 = passed).
add_executable(larecomp_archive_split_test EXCLUDE_FROM_ALL
    src/mc_engine/music/archive_split_test.cpp)

# Mid-chunk seek for custom passthrough music waves (src/mc_engine/music/passthrough_seek.h):
#   cmake --build <build dir> --target larecomp_passthrough_seek_test, then run <build dir>/larecomp_passthrough_seek_test (exit 0 = passed).
add_executable(larecomp_passthrough_seek_test EXCLUDE_FROM_ALL
    src/mc_engine/music/passthrough_seek_test.cpp)
target_compile_features(larecomp_passthrough_seek_test PRIVATE cxx_std_20)
target_include_directories(larecomp_passthrough_seek_test PRIVATE src)

# What LARecomp does with each option of the command line (src/settings/cli_rules.h: which options the SDK keeps, which setting
# belongs to a driver that is not loaded this run, what a name nothing knows costs) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_cli_rules_test, then run <build dir>/larecomp_cli_rules_test (exit 0 = passed).
add_executable(larecomp_cli_rules_test EXCLUDE_FROM_ALL
    src/settings/cli_rules_test.cpp)
target_include_directories(larecomp_cli_rules_test PRIVATE src)

# What a join of the server browser does about an open pause menu (src/mc_engine/online/server_browser/browser_join_core.h: it closes the menu
# the way CONTINUE does and starts only when the game runs again) has a check that needs no game and no server:
#   cmake --build <build dir> --target larecomp_browser_join_core_test, then run <build dir>/larecomp_browser_join_core_test (exit 0 = passed).
add_executable(larecomp_browser_join_core_test EXCLUDE_FROM_ALL
    src/mc_engine/online/server_browser/browser_join_core_test.cpp)
target_include_directories(larecomp_browser_join_core_test PRIVATE src/mc_engine/online/server_browser)

# The game-side browser worker against loopback master and relay fakes:
# cmake --build <build dir> --target larecomp_browser_client_offline_test, then run it.
add_executable(larecomp_browser_client_offline_test EXCLUDE_FROM_ALL
    src/mc_engine/online/server_browser/browser_client_offline_test.cpp
    src/mc_engine/online/server_browser/browser_client.cpp
    src/mc_engine/online/server_browser/browser_query.cpp
    src/mc_engine/online/relay_info.cpp
    src/mc_engine/online/relay_info_config.cpp
    src/mc_engine/online/rate_my_ride/rmr_net.cpp)
target_include_directories(larecomp_browser_client_offline_test BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src/mc_engine/online/identity/test/stubs")
target_include_directories(larecomp_browser_client_offline_test PRIVATE src)
if(WIN32)
    target_link_libraries(larecomp_browser_client_offline_test PRIVATE ws2_32)
endif()
if(Threads_FOUND)
    target_link_libraries(larecomp_browser_client_offline_test PRIVATE Threads::Threads)
endif()

# The Rate My Ride target and request guard, without the game:
# cmake --build <build dir> --target larecomp_rmr_target_test, then run it.
add_executable(larecomp_rmr_target_test EXCLUDE_FROM_ALL
    src/mc_engine/online/server_browser/rmr_target_test.cpp
    src/mc_engine/online/rate_my_ride/rmr_net.cpp)
if(WIN32)
    target_link_libraries(larecomp_rmr_target_test PRIVATE ws2_32)
endif()

# A player's server without Rate My Ride (rate_my_ride/rmr_fallback.h): which server is chosen, and what the
# online tool remembers of it. Loopback only.
add_executable(larecomp_rmr_fallback_test EXCLUDE_FROM_ALL
    src/mc_engine/online/server_browser/rmr_fallback_test.cpp
    src/mc_engine/online/rate_my_ride/rmr_net.cpp
    src/mc_engine/online/rate_my_ride/rmr_protocol.cpp)
if(WIN32)
    target_link_libraries(larecomp_rmr_fallback_test PRIVATE ws2_32)
    target_compile_definitions(larecomp_rmr_fallback_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
if(Threads_FOUND)
    target_link_libraries(larecomp_rmr_fallback_test PRIVATE Threads::Threads)
endif()

# A socket write whose peer has closed reports failure instead of raising SIGPIPE (online/socket_safety.h):
# a fake listener accepts and closes while the client keeps sending.
# cmake --build <build dir> --target larecomp_socket_safety_test, then run it (exit 0 = passed).
add_executable(larecomp_socket_safety_test EXCLUDE_FROM_ALL
    src/mc_engine/online/socket_safety_test.cpp
    src/mc_engine/online/rate_my_ride/rmr_net.cpp)
if(WIN32)
    target_link_libraries(larecomp_socket_safety_test PRIVATE ws2_32)
endif()
if(Threads_FOUND)
    target_link_libraries(larecomp_socket_safety_test PRIVATE Threads::Threads)
endif()

add_executable(larecomp_run_ready_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/run_ready_test.cpp)
add_executable(larecomp_title_puddle_probe_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/title_puddle_probe_test.cpp)
target_include_directories(larecomp_title_puddle_probe_test PRIVATE src)

# The --join_server launch argument (src/mc_engine/online/server_browser/join_server_core.h: the grammar, the room match, the status file the
# launcher reads) has a check that needs no game and no server:
#   cmake --build <build dir> --target larecomp_join_server_test, then run <build dir>/larecomp_join_server_test (exit 0 = passed).
add_executable(larecomp_join_server_test EXCLUDE_FROM_ALL
    src/mc_engine/online/server_browser/join_server_core_test.cpp)
target_include_directories(larecomp_join_server_test PRIVATE src)

# The table of change-callback guards (src/settings/watch_table.h) and the exit crash of 2026-11-21 (the exe's static destruction released a
# guard of a setting the SDK had already destroyed, an access violation in Mtx_lock about every other run) have a check that needs no game, but
# it uses the SDK's own settings, so it links rex::base (rexbase.dll next to it or on the PATH) and, like every SDK executable, takes the SDK's
# operator new and delete forwarders (a guard is allocated in rexbase.dll and freed in the test: two heaps would corrupt it):
#   cmake --build <build dir> --target larecomp_watch_table_test, then run <build dir>/larecomp_watch_table_test (exit 0 = passed).
add_executable(larecomp_watch_table_test EXCLUDE_FROM_ALL
    src/settings/watch_table_test.cpp)
target_include_directories(larecomp_watch_table_test PRIVATE src)
target_link_libraries(larecomp_watch_table_test PRIVATE rex::base)
rexglue_link_host_allocator(larecomp_watch_table_test)

add_executable(larecomp_input_defaults_test EXCLUDE_FROM_ALL src/settings/input_defaults_test.cpp)
target_include_directories(larecomp_input_defaults_test PRIVATE src)
target_link_libraries(larecomp_input_defaults_test PRIVATE rex::base)
rexglue_link_host_allocator(larecomp_input_defaults_test)

# The game's defaults for the SDK's runtime settings (src/settings/runtime_defaults.h: the title memory cap) have a check that needs no game:
# the default applies, and a value in larecomp.toml wins over it. It uses the SDK's own settings, so it links rex::base like the checks above:
#   cmake --build <build dir> --target larecomp_runtime_defaults_test, then run <build dir>/larecomp_runtime_defaults_test (exit 0 = passed).
add_executable(larecomp_runtime_defaults_test EXCLUDE_FROM_ALL
    src/settings/runtime_defaults_test.cpp)
target_include_directories(larecomp_runtime_defaults_test PRIVATE src)
target_link_libraries(larecomp_runtime_defaults_test PRIVATE rex::base)
rexglue_link_host_allocator(larecomp_runtime_defaults_test)

add_executable(larecomp_sdk_config_test EXCLUDE_FROM_ALL src/settings/sdk_config_test.cpp)
target_include_directories(larecomp_sdk_config_test PRIVATE src)
target_link_libraries(larecomp_sdk_config_test PRIVATE rex::base)
rexglue_link_host_allocator(larecomp_sdk_config_test)

# LARecomp's log categories (larecomp_app, larecomp_crash, mc) are added to the process logger before their first line (spdlog_console.h: AddLarecompLogCategories; the
# 2026-11-22 runs ended with "log category larecomp_crash is not registered": the old call in OnConfigure never ran, the SDK's interface factory is not published yet there).
# The check needs no game, but it links rex::base (rexbase.dll next to it or on the PATH) and the SDK's operator new and delete forwarders, and compiles spdlog_console.cpp:
#   cmake --build <build dir> --target larecomp_log_category_test, then run <build dir>/larecomp_log_category_test (exit 0 = passed).
add_executable(larecomp_log_category_test EXCLUDE_FROM_ALL
    src/log_category_test.cpp
    src/spdlog_console.cpp)
target_include_directories(larecomp_log_category_test PRIVATE src)
target_link_libraries(larecomp_log_category_test PRIVATE rex::base)
rexglue_link_host_allocator(larecomp_log_category_test)

# ValidatedString (src/settings/validated_setting.h: frame_step_cap, the one SettingBase LARecomp implements itself) has a check against the SDK's
# own settings, built like the one above (rex::base, rexbase.dll on the PATH, the SDK's operator new and delete forwarders):
#   cmake --build <build dir> --target larecomp_validated_setting_test, then run <build dir>/larecomp_validated_setting_test (exit 0 = passed).
add_executable(larecomp_validated_setting_test EXCLUDE_FROM_ALL
    src/settings/validated_setting_test.cpp)
target_include_directories(larecomp_validated_setting_test PRIVATE src)
target_link_libraries(larecomp_validated_setting_test PRIVATE rex::base)
rexglue_link_host_allocator(larecomp_validated_setting_test)

# The settings table that a guest thread still reads while the process ends (src/settings/immortal.h: never destroyed; the exit crash of
# 2026-11-21, 2 ms after "Process exiting normally", in larecomp::settings::Find) has a check that needs no game: it runs a child process through
# the exit with a straggler thread looking names up, once with a plain static (the control: the crash's order happens) and once with Immortal:
#   cmake --build <build dir> --target larecomp_immortal_test, then run <build dir>/larecomp_immortal_test (exit 0 = passed).
add_executable(larecomp_immortal_test EXCLUDE_FROM_ALL
    src/settings/immortal_test.cpp)
target_include_directories(larecomp_immortal_test PRIVATE src)

# How the process ends once the orderly shutdown is done (src/exit_fast.h: no C runtime exit, so no static destructor and no DLL detach can meet
# a thread the SDK left running; the flush hooks, the note and fflush(nullptr) run first) has a check that needs no game: child processes run a
# real exit with a straggler thread (the control: the old return from main meets the destroyed table, status 77; the fast exit does not), the exit
# code, the order of the hooks, a write queued just before the exit (it lands with its hook, it is lost without) and an unflushed stdio stream:
#   cmake --build <build dir> --target larecomp_exit_fast_test, then run <build dir>/larecomp_exit_fast_test (exit 0 = passed).
add_executable(larecomp_exit_fast_test EXCLUDE_FROM_ALL
    src/exit_fast_test.cpp)
target_include_directories(larecomp_exit_fast_test PRIVATE src)

# When a close that has not finished is ended as hung (src/close_watchdog.h: 5 s with no progress of the renderer's shutdown, 8 s inside the graphics
# driver's final teardown call, 12 s at the most; the 4.4 to 4.7 s Vulkan teardowns of 2026-11-20 to 11-22 that the old fixed 5 s ended 0.3 s early) has
# a check that needs no game: the logged timelines replayed on a clock of its own, the hangs that must still end, the cap and the words of the line:
#   cmake --build <build dir> --target larecomp_close_watchdog_test, then run <build dir>/larecomp_close_watchdog_test (exit 0 = passed).
add_executable(larecomp_close_watchdog_test EXCLUDE_FROM_ALL
    src/close_watchdog_test.cpp)
target_include_directories(larecomp_close_watchdog_test PRIVATE src)

# What the app does when the game ends by itself (src/title_exit_rules.h: the game's own request to start again, its limit of one,
# the command line option that carries it) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_title_exit_rules_test, then run <build dir>/larecomp_title_exit_rules_test (exit 0 = passed).
add_executable(larecomp_title_exit_rules_test EXCLUDE_FROM_ALL
    src/title_exit_rules_test.cpp)
target_include_directories(larecomp_title_exit_rules_test PRIVATE src)
target_compile_definitions(larecomp_title_exit_rules_test PRIVATE LARECOMP_APP_SOURCE="${CMAKE_CURRENT_SOURCE_DIR}/src/larecomp_app.cpp")

# The steps of a close that the watchdog's report names (src/close_phases.h: their order, names and keys, forward-only, and the blocker of the hidden setting
# mcla_hang_close_at) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_close_phases_test, then run <build dir>/larecomp_close_phases_test (exit 0 = passed).
add_executable(larecomp_close_phases_test EXCLUDE_FROM_ALL
    src/close_phases_test.cpp)
target_include_directories(larecomp_close_phases_test PRIVATE src)

# The thread report that a hung close writes (src/hang_report.h, hang_report_os.cpp) has a check that needs no game: the report on fake threads (the caps, the order, the
# lines, a planted allocation, log line or missed resume between a suspend and its resume, a symbol lookup that never returns) and the real thing on this machine's own
# threads (a thread parked in a known function shows up with a stack, and none is left suspended):
#   cmake --build <build dir> --target larecomp_hang_report_test, then run <build dir>/larecomp_hang_report_test (exit 0 = passed).
add_executable(larecomp_hang_report_test EXCLUDE_FROM_ALL
    src/hang_report_test.cpp
    src/hang_report_os.cpp)
target_include_directories(larecomp_hang_report_test PRIVATE src)
if(Threads_FOUND)
    target_link_libraries(larecomp_hang_report_test PRIVATE Threads::Threads)
endif()
if(WIN32 AND MINGW)
    target_link_libraries(larecomp_hang_report_test PRIVATE dbghelp)
endif()

# Which folder the shader packs go in (src/bootprogress/pack_folder_rules.h: only a cache folder the player named moves them, not LARecomp's
# own default for cache_root) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_pack_folder_test, then run <build dir>/larecomp_pack_folder_test (exit 0 = passed).
add_executable(larecomp_pack_folder_test EXCLUDE_FROM_ALL
    src/bootprogress/pack_folder_rules_test.cpp)
target_include_directories(larecomp_pack_folder_test PRIVATE src)

# The city pack's start-up rules (src/bootprogress/city_pack_rules.h: which state the renderer is told, when the game builds the pack in the background and with how many
# workers, the words of the log and the @citypack lines of --build_city_pack) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_city_pack_rules_test, then run <build dir>/larecomp_city_pack_rules_test (exit 0 = passed).
add_executable(larecomp_city_pack_rules_test EXCLUDE_FROM_ALL
    src/bootprogress/city_pack_rules_test.cpp)
target_include_directories(larecomp_city_pack_rules_test PRIVATE src)

# A PC with neither Direct3D 12 nor Vulkan is told so and the game closes (src/gpu/graphics_support.h: the rule and the box's words):
#   cmake --build <build dir> --target larecomp_graphics_support_test, then run <build dir>/larecomp_graphics_support_test (exit 0 = passed).
add_executable(larecomp_graphics_support_test EXCLUDE_FROM_ALL src/gpu/graphics_support_test.cpp)
target_include_directories(larecomp_graphics_support_test PRIVATE src/gpu)

# Controller vibration across a switch out of the game and back, with a fake pad (src/mc_engine/input/vibration_focus_core.h):
#   cmake --build <build dir> --target larecomp_vibration_focus_test, then run <build dir>/larecomp_vibration_focus_test (exit 0 = passed).
add_executable(larecomp_vibration_focus_test EXCLUDE_FROM_ALL src/mc_engine/input/vibration_focus_test.cpp)

# Which renderer each value of the SDK's gpu.driver means (src/gpu/renderer_choice.h: LARecomp's own, or the SDK's Xenia GPU), and the hidden
# way back to the XENIA renderer (src/gpu/renderer_fallback.h: the debug row's picks, the box's words and its larecomp.toml write through the
# profile store, the count of starts that never got going) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_renderer_choice_test, then run <build dir>/larecomp_renderer_choice_test (exit 0 = passed).
add_executable(larecomp_renderer_choice_test EXCLUDE_FROM_ALL
    src/gpu/renderer_choice_test.cpp
    src/profile/larecomp_profile_store.cpp)
target_include_directories(larecomp_renderer_choice_test PRIVATE src/gpu src/profile src)  # src: renderer_fallback.h includes settings/immortal.h

# The two-button box of the compatibility renderer offer (src/gpu/choice_box.h, Windows: its labels fit its buttons, the action is first and the
# default) has a check that needs no game and shows nothing on the screen (the dialog is built hidden and looked at from its own message loop):
#   cmake --build <build dir> --target larecomp_choice_box_test, then run <build dir>/larecomp_choice_box_test [--aware] [--shot <folder>]
# (exit 0 = passed; off Windows it passes at once). The layout numbers it relies on are checked in larecomp_renderer_choice_test.
add_executable(larecomp_choice_box_test EXCLUDE_FROM_ALL
    src/gpu/choice_box_test.cpp
    src/gpu/choice_box.cpp)
target_include_directories(larecomp_choice_box_test PRIVATE src/gpu)
if(WIN32)
    target_link_libraries(larecomp_choice_box_test PRIVATE user32 gdi32)
endif()

# The device watcher's table of present HID interfaces, its retry schedule and the DualSense effect worker's mailbox and write pacing
# (src/mc_engine/input/device_watch_core.h, trigger_mailbox.h) have a check that needs no game (real threads for the mailbox):
#   cmake --build <build dir> --target larecomp_device_watch_test, then run <build dir>/larecomp_device_watch_test (exit 0 = passed).
add_executable(larecomp_device_watch_test EXCLUDE_FROM_ALL
    src/mc_engine/input/device_watch_test.cpp)
target_include_directories(larecomp_device_watch_test PRIVATE src src/mc_engine)
if(Threads_FOUND)
    target_link_libraries(larecomp_device_watch_test PRIVATE Threads::Threads)
endif()

# The active-device state machine (src/mc_engine/input/input_state_core.h: pad / mouse / key filters, the last-input-wins rules, hot-plug, the
# generation) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_input_state_test, then run <build dir>/larecomp_input_state_test (exit 0 = passed).
add_executable(larecomp_input_state_test EXCLUDE_FROM_ALL
    src/mc_engine/input/input_state_test.cpp)
target_include_directories(larecomp_input_state_test PRIVATE src src/mc_engine)
if(Threads_FOUND)
    target_link_libraries(larecomp_input_state_test PRIVATE Threads::Threads)
endif()

# The keys and clicks Steam sends for a Steam Controller's own presses are swallowed (src/mc_engine/input/steam_echo_core.h):
#   cmake --build <build dir> --target larecomp_steam_echo_test, then run <build dir>/larecomp_steam_echo_test (exit 0 = passed).
add_executable(larecomp_steam_echo_test EXCLUDE_FROM_ALL
    src/mc_engine/input/steam_echo_test.cpp)
target_include_directories(larecomp_steam_echo_test PRIVATE src src/mc_engine)

# The held-hour sources and the guest hooks that apply them before fog.
add_executable(larecomp_time_of_day_test EXCLUDE_FROM_ALL
    src/mc_engine/gameplay/time_of_day_test.cpp)

# The scene file's parser, timeline, clock and reload rule (src/mc_engine/cinematic/scene.h) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_scene_test, then run <build dir>/larecomp_scene_test (exit 0 = passed).
add_executable(larecomp_scene_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/scene_test.cpp
    src/mc_engine/cinematic/scene.cpp)
target_include_directories(larecomp_scene_test PRIVATE src src/mc_engine/cinematic)
# Which scene is asked for (src/mc_engine/cinematic/scene_want.h: the cell behind mcla_scene, header only), on a fake settings registry that
# refuses a watch before RegisterAll like 0.11's, plus a source check that no change callback is added from a static initializer:
#   cmake --build <build dir> --target larecomp_scene_want_test, then run <build dir>/larecomp_scene_want_test (exit 0 = passed).
add_executable(larecomp_scene_want_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/scene_want_test.cpp)
target_include_directories(larecomp_scene_want_test PRIVATE src src/mc_engine/cinematic)
if(Threads_FOUND)
    target_link_libraries(larecomp_scene_want_test PRIVATE Threads::Threads)
endif()
# The camera rig's maths, track parser and evaluator (src/mc_engine/cinematic/camera.h) have one too:
#   cmake --build <build dir> --target larecomp_camera_test, then run <build dir>/larecomp_camera_test (exit 0 = passed).
add_executable(larecomp_camera_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/camera_test.cpp
    src/mc_engine/cinematic/camera.cpp
    src/mc_engine/cinematic/scene.cpp
    src/mc_engine/cinematic/spots.cpp
    src/mc_engine/cinematic/path_follow.cpp)
target_include_directories(larecomp_camera_test PRIVATE src src/mc_engine/cinematic)
# A car part with no instance (hooks/part_attach_guard.h): where the pointer is and what is done about a null one.
add_executable(larecomp_part_attach_guard_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/part_attach_guard_test.cpp)
target_include_directories(larecomp_part_attach_guard_test PRIVATE src)
# The scene's named places (src/mc_engine/cinematic/spots.h: the spot words of a statement, the spots file's reader, the lookup of the files a scene uses) and the
# way scene.cpp turns spot words into numbers have a check that needs no game (with scene files as arguments it prints their statements, spots resolved):
#   cmake --build <build dir> --target larecomp_spots_test, then run <build dir>/larecomp_spots_test (exit 0 = passed).
add_executable(larecomp_spots_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/spots_test.cpp
    src/mc_engine/cinematic/spots.cpp
    src/mc_engine/cinematic/scene.cpp)
target_include_directories(larecomp_spots_test PRIVATE src src/mc_engine/cinematic)
# The scene's cars (car_verbs.h, car_registry.h, car_spawn.h: the statements (header only), the registry of poses and the script of native calls, pure) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_cars_test, then run <build dir>/larecomp_cars_test (exit 0 = passed).
add_executable(larecomp_cars_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/cars_test.cpp
    src/mc_engine/cinematic/car_registry.cpp
    src/mc_engine/cinematic/car_spawn.cpp
    src/mc_engine/cinematic/ambient_car.cpp
    src/mc_engine/cinematic/path_follow.cpp)
target_include_directories(larecomp_cars_test PRIVATE src src/mc_engine/cinematic)
# A scene car's route (path_follow.h: the file, the speed along it, the heading, the cut into the AI's destinations: pure) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_path_test, then run <build dir>/larecomp_path_test (exit 0 = passed; with route files as arguments it summarises each).
add_executable(larecomp_path_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/path_follow_test.cpp
    src/mc_engine/cinematic/path_follow.cpp)
target_include_directories(larecomp_path_test PRIVATE src src/mc_engine/cinematic)
# The Director's atlas (director/atlas_core.h: decoding the lamps, the rail network, the car table from a byte buffer, the queries, a route along the roads, the camera
# maths, the JSON files: pure) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_atlas_test, then run <build dir>/larecomp_atlas_test (exit 0 = passed; with --rails <traffic.xrn decompressed> it
#   decodes that and prints what it found).
add_executable(larecomp_atlas_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/director/atlas_core_test.cpp
    src/mc_engine/cinematic/director/atlas_core.cpp)
target_include_directories(larecomp_atlas_test PRIVATE src/mc_engine/cinematic/director)
# ... and its JSON answers (atlas_answers.h), which need the command layer's json.h / json.cpp (package A): the target exists once those are in the tree.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/mc_engine/cinematic/director/json.cpp")
    add_executable(larecomp_atlas_answers_test EXCLUDE_FROM_ALL
        src/mc_engine/cinematic/director/atlas_answers_test.cpp
        src/mc_engine/cinematic/director/atlas_answers.cpp
        src/mc_engine/cinematic/director/atlas_core.cpp
        src/mc_engine/cinematic/director/json.cpp)
    target_include_directories(larecomp_atlas_answers_test PRIVATE src/mc_engine/cinematic/director src)  # src: director/json.cpp includes settings/immortal.h
endif()
# What a settings save does with a cvar a scene holds (src/mc_engine/core/config_save.h, DecideCvarSave, a plain function) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_config_save_test, then run <build dir>/larecomp_config_save_test (exit 0 = passed).
add_executable(larecomp_config_save_test EXCLUDE_FROM_ALL
    src/mc_engine/core/config_save_test.cpp)
target_include_directories(larecomp_config_save_test PRIVATE src src/mc_engine)
# The always-on keyboard's event latch, the mouse keys and the neutral pad rule (src/mc_engine/input/kbm_input.h, header only) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_kbm_input_test, then run <build dir>/larecomp_kbm_input_test (exit 0 = passed).
add_executable(larecomp_kbm_input_test EXCLUDE_FROM_ALL
    src/mc_engine/input/kbm_input_test.cpp)
target_include_directories(larecomp_kbm_input_test PRIVATE src src/mc_engine)
# Keyboard page decisions and native-form callbacks, without a game process.
add_executable(larecomp_keyboard_menu_test EXCLUDE_FROM_ALL
    src/mc_engine/menus/keyboard_menu_test.cpp)
target_include_directories(larecomp_keyboard_menu_test PRIVATE src)
add_executable(larecomp_keyboard_menu_native_test EXCLUDE_FROM_ALL
    src/mc_engine/menus/keyboard_menu_native_test.cpp)
target_include_directories(larecomp_keyboard_menu_native_test PRIVATE src)
add_executable(larecomp_keyboard_availability_test EXCLUDE_FROM_ALL
    src/settings_ui/keyboard_availability_test.cpp)
target_include_directories(larecomp_keyboard_availability_test PRIVATE src)
add_executable(larecomp_keyboard_capture_stress_test EXCLUDE_FROM_ALL
    src/mc_engine/menus/keyboard_capture_stress_test.cpp)
target_include_directories(larecomp_keyboard_capture_stress_test PRIVATE src)
add_executable(larecomp_catalog_startup_test EXCLUDE_FROM_ALL
    src/settings_ui/catalog_startup_test.cpp)
target_include_directories(larecomp_catalog_startup_test PRIVATE src)
find_package(Threads)
if(Threads_FOUND)
    target_link_libraries(larecomp_kbm_input_test PRIVATE Threads::Threads)
    target_link_libraries(larecomp_keyboard_menu_native_test PRIVATE Threads::Threads)
    target_link_libraries(larecomp_keyboard_capture_stress_test PRIVATE Threads::Threads)
    target_link_libraries(larecomp_catalog_startup_test PRIVATE Threads::Threads)
endif()
enable_testing()
add_test(NAME keyboard_capture_stress COMMAND larecomp_keyboard_capture_stress_test)
foreach(case busy timeout refused)
    add_test(NAME catalog_startup_${case} COMMAND larecomp_catalog_startup_test ${case})
endforeach()
# Mouse look and keyboard steering's pure part (src/mc_engine/input/mouse_look_core.h, header only: the raw delta sum, the relative-mode gate, the look angles and their return behind
# the car, the steering ramp, the sensitivity rule) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_mouse_look_test, then run <build dir>/larecomp_mouse_look_test (exit 0 = passed).
add_executable(larecomp_mouse_look_test EXCLUDE_FROM_ALL
    src/mc_engine/input/mouse_look_test.cpp)
target_include_directories(larecomp_mouse_look_test PRIVATE src src/mc_engine)
if(Threads_FOUND)
    target_link_libraries(larecomp_mouse_look_test PRIVATE Threads::Threads)
endif()
# Keyboard steering's game-rate policy and source handoff, without the game.
add_executable(larecomp_keyboard_steering_test EXCLUDE_FROM_ALL
    src/mc_engine/input/keyboard_steering_test.cpp)
target_include_directories(larecomp_keyboard_steering_test PRIVATE src src/mc_engine)
if(Threads_FOUND)
    target_link_libraries(larecomp_keyboard_steering_test PRIVATE Threads::Threads)
endif()
# The camera shake's rate (src/mc_engine/camera/camera_shake_core.h) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_camera_shake_test, then run <build dir>/larecomp_camera_shake_test (exit 0 = passed).
add_executable(larecomp_camera_shake_test EXCLUDE_FROM_ALL
    src/mc_engine/camera/camera_shake_test.cpp)
target_include_directories(larecomp_camera_shake_test PRIVATE src src/mc_engine)
# The camera boom's position filter at any frame rate (src/mc_engine/camera/camera_boom_filter_core.h) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_camera_boom_filter_test, then run <build dir>/larecomp_camera_boom_filter_test (exit 0 = passed).
add_executable(larecomp_camera_boom_filter_test EXCLUDE_FROM_ALL
    src/mc_engine/camera/camera_boom_filter_test.cpp)
target_include_directories(larecomp_camera_boom_filter_test PRIVATE src src/mc_engine)

# The drawn position of traffic cars with uneven frames (src/mc_engine/hooks/traffic_step_core.h) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_traffic_step_test, then run <build dir>/larecomp_traffic_step_test (exit 0 = passed).
add_executable(larecomp_traffic_step_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/traffic_step_test.cpp)
target_include_directories(larecomp_traffic_step_test PRIVATE src src/mc_engine)

# The drawn body lean of traffic cars at high frame rates (src/mc_engine/hooks/traffic_lean_core.h) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_traffic_lean_test, then run <build dir>/larecomp_traffic_lean_test (exit 0 = passed).
add_executable(larecomp_traffic_lean_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/traffic_lean_test.cpp)
target_include_directories(larecomp_traffic_lean_test PRIVATE src src/mc_engine)

# The gameplay cameras' mouse look geometry (src/mc_engine/camera/camera_orbit_core.h, header only: the orbit about the car's middle, the mounted cameras turning
# in place, the elevation limits) has a check that needs no game, and replays a recording made with cam_orbit_record:
#   cmake --build <build dir> --target larecomp_camera_orbit_test, then run <build dir>/larecomp_camera_orbit_test [cam_orbit.csv] (exit 0 = passed).
add_executable(larecomp_camera_orbit_test EXCLUDE_FROM_ALL
    src/mc_engine/camera/camera_orbit_test.cpp)
target_include_directories(larecomp_camera_orbit_test PRIVATE src src/mc_engine)

# The mouse's turn kept out of the camera boom's position filter (camera/boom_unturn_core.h), against a model of that filter.
add_executable(larecomp_boom_unturn_test EXCLUDE_FROM_ALL
    src/mc_engine/camera/boom_unturn_test.cpp)
target_include_directories(larecomp_boom_unturn_test PRIVATE src src/mc_engine)

# When a race camera that was never handed back is reported and given back (hooks/race_camera_rule.h).
add_executable(larecomp_race_camera_rule_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/race_camera_rule_test.cpp)
target_include_directories(larecomp_race_camera_rule_test PRIVATE src)

add_executable(larecomp_local_races_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/local_races_test.cpp)
target_include_directories(larecomp_local_races_test PRIVATE src)

# What the loading wait before a warp is held by, when the log says so and when it is ended (hooks/warper_wait.h).
add_executable(larecomp_warper_wait_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/warper_wait_test.cpp)
target_include_directories(larecomp_warper_wait_test PRIVATE src)

# The UI movies' 30 a second steps and the blend between them (hooks/ui_glide_core.h), at several frame rates.
add_executable(larecomp_ui_glide_test EXCLUDE_FROM_ALL
    src/mc_engine/hooks/ui_glide_core_test.cpp)
target_include_directories(larecomp_ui_glide_test PRIVATE src)

# The mouse in the menus' pure part (src/mc_engine/input/menu_mouse_core.h, header only: the window -> stage mapping, the instance matrices, the row boxes and their hit test, the settings rows'
# arrow zones, the click / hover / wheel plans, the press pacing, the highlight walk) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_menu_mouse_test, then run <build dir>/larecomp_menu_mouse_test (exit 0 = passed).
add_executable(larecomp_menu_mouse_test EXCLUDE_FROM_ALL
    src/mc_engine/input/menu_mouse_test.cpp)
target_include_directories(larecomp_menu_mouse_test PRIVATE src src/mc_engine)
find_package(Python3 3.10 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    enable_testing()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_menu_mouse_wiring.py")
        set(_menu_wiring_msvc)
        if(MSVC)
            set(_menu_wiring_msvc --msvc)
        endif()
        add_test(NAME larecomp_menu_mouse_wiring
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_menu_mouse_wiring.py"
                --source "${CMAKE_CURRENT_SOURCE_DIR}/src/mc_engine/input/menu_mouse.cpp"
                --include "${CMAKE_CURRENT_SOURCE_DIR}/src" --compiler "${CMAKE_CXX_COMPILER}"
                --out "${CMAKE_CURRENT_BINARY_DIR}/menu-mouse-wiring" ${_menu_wiring_msvc})
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/mc_engine/input/test_keyboard_steering_wiring.py")
        set(_steering_wiring_msvc 0)
        if(MSVC)
            set(_steering_wiring_msvc 1)
        endif()
        add_test(NAME larecomp_keyboard_steering_wiring
            COMMAND "${CMAKE_COMMAND}" -E env "CXX=${CMAKE_CXX_COMPILER}" "LARECOMP_WIRING_MSVC=${_steering_wiring_msvc}"
                "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/src/mc_engine/input/test_keyboard_steering_wiring.py")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/mc_engine/hooks/test_axle_wiring.py")
        add_test(NAME larecomp_axle_wiring
            COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/src/mc_engine/hooks/test_axle_wiring.py")
    endif()
endif()
# The live button prompts' pure part (src/mc_engine/input/prompt_glyphs.h, header only: the slot tables, the menu / road context, which art each glyph family shows, the PlayStation sources and
# their override, the reading back of the game's DXT5 bitmaps) has a check that needs no game:
#   cmake --build <build dir> --target larecomp_prompt_glyphs_test, then run <build dir>/larecomp_prompt_glyphs_test (exit 0 = passed).
add_executable(larecomp_prompt_glyphs_test EXCLUDE_FROM_ALL
    src/mc_engine/input/prompt_glyphs_test.cpp)
target_include_directories(larecomp_prompt_glyphs_test PRIVATE src src/mc_engine)
# The keys that answer a script's controller question (src/mc_engine/input/script_keys.h):
#   cmake --build <build dir> --target larecomp_script_keys_test, then run <build dir>/larecomp_script_keys_test (exit 0 = passed).
add_executable(larecomp_script_keys_test EXCLUDE_FROM_ALL
    src/mc_engine/input/script_keys_test.cpp)
target_include_directories(larecomp_script_keys_test PRIVATE src src/mc_engine)
# The free camera's flight, the pad, the recorder's chords and the raw track file (src/mc_engine/cinematic/freecam.h):
#   cmake --build <build dir> --target larecomp_freecam_test, then run <build dir>/larecomp_freecam_test (exit 0 = passed).
add_executable(larecomp_freecam_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/freecam_test.cpp
    src/mc_engine/cinematic/freecam.cpp
    src/mc_engine/cinematic/camera.cpp
    src/mc_engine/cinematic/scene.cpp
    src/mc_engine/cinematic/path_follow.cpp)
target_include_directories(larecomp_freecam_test PRIVATE src src/mc_engine/cinematic)
# The scene's `split` track (the parser's keys and EvaluateSplit) has a check of its own, also without the game:
#   cmake --build <build dir> --target larecomp_split_track_test, then run <build dir>/larecomp_split_track_test (exit 0 = passed).
add_executable(larecomp_split_track_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/split_track_test.cpp
    src/mc_engine/cinematic/scene.cpp)
target_include_directories(larecomp_split_track_test PRIVATE src src/mc_engine/cinematic)
add_executable(larecomp_preset_track_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/director/preset_track_test.cpp
    src/mc_engine/cinematic/director/json.cpp
    src/mc_engine/cinematic/director/scene_edit.cpp
    src/mc_engine/cinematic/scene.cpp)
target_include_directories(larecomp_preset_track_test PRIVATE src)

# The Director's pure parts (src/mc_engine/cinematic/director: the JSON of the wire, the command engine and its argument check, the console grammar, the line server over real
# loopback sockets, the camera projection, the route reducer, the path rule, the PNG writer) have a check that needs no game:
#   cmake --build <build dir> --target larecomp_director_test, then run <build dir>/larecomp_director_test (exit 0 = passed).
add_executable(larecomp_director_test EXCLUDE_FROM_ALL
    src/os/file_replace.cpp
    src/mc_engine/cinematic/director/director_test.cpp
    src/mc_engine/cinematic/director/handlers_input.cpp
    src/mc_engine/cinematic/director/json.cpp
    src/mc_engine/cinematic/director/command.cpp
    src/mc_engine/cinematic/director/line_server.cpp
    src/mc_engine/cinematic/director/scene_edit.cpp
    src/mc_engine/cinematic/director/director_math.cpp
    src/mc_engine/cinematic/director/png_writer.cpp
    src/mc_engine/cinematic/scene.cpp
    src/mc_engine/cinematic/camera.cpp
    src/mc_engine/cinematic/freecam.cpp
    src/mc_engine/cinematic/path_follow.cpp)
target_include_directories(larecomp_director_test PRIVATE src src/mc_engine/cinematic src/mc_engine/cinematic/director)
if(Threads_FOUND)
    target_link_libraries(larecomp_director_test PRIVATE Threads::Threads)
endif()
if(WIN32)
    target_link_libraries(larecomp_director_test PRIVATE ws2_32)
endif()
# The scene file's line-addressed edits (insert, replace, delete, move, param; comments and layout kept; the stale rule; the diff):
#   cmake --build <build dir> --target larecomp_scene_edit_test, then run <build dir>/larecomp_scene_edit_test (exit 0 = passed).
add_executable(larecomp_scene_edit_test EXCLUDE_FROM_ALL
    src/mc_engine/cinematic/director/scene_edit_test.cpp
    src/mc_engine/cinematic/director/scene_edit.cpp
    src/mc_engine/cinematic/director/json.cpp
    src/mc_engine/cinematic/scene.cpp)
target_include_directories(larecomp_scene_edit_test PRIVATE src src/mc_engine/cinematic src/mc_engine/cinematic/director)

# The Director panel's pure parts (src/mc_engine/ui/director_timeline.h: lanes, markers, the time axis, snapping, drags; director_gizmos.h: the projection into the window
# and the lines of the routes and the camera's path; director_panel_core.h: every action of the panel as a command of the command layer, checked against the real SceneEdit)
# have a check that needs no game:
#   cmake --build <build dir> --target larecomp_director_panel_test, then run <build dir>/larecomp_director_panel_test (exit 0 = passed).
add_executable(larecomp_director_panel_test EXCLUDE_FROM_ALL
    src/os/file_replace.cpp
    src/mc_engine/ui/director_panel_test.cpp
    src/mc_engine/ui/director_timeline.cpp
    src/mc_engine/ui/director_gizmos.cpp
    src/mc_engine/ui/director_panel_core.cpp
    src/mc_engine/cinematic/director/json.cpp
    src/mc_engine/cinematic/director/command.cpp
    src/mc_engine/cinematic/director/line_server.cpp
    src/mc_engine/cinematic/director/scene_edit.cpp
    src/mc_engine/cinematic/director/director_math.cpp
    src/mc_engine/cinematic/director/png_writer.cpp
    src/mc_engine/cinematic/scene.cpp
    src/mc_engine/cinematic/camera.cpp
    src/mc_engine/cinematic/freecam.cpp
    src/mc_engine/cinematic/path_follow.cpp)
target_include_directories(larecomp_director_panel_test PRIVATE src src/mc_engine/cinematic src/mc_engine/cinematic/director src/mc_engine/ui)
if(Threads_FOUND)
    target_link_libraries(larecomp_director_panel_test PRIVATE Threads::Threads)
endif()
if(WIN32)
    target_link_libraries(larecomp_director_panel_test PRIVATE ws2_32)
endif()

if(REXGLUE_ENABLE_XEO3_TARGET)
    # The XEO3 DLL is a separate build, not a variant of this one: it needs the
    # XEO3 Clang fork (this project's compiler cannot produce the calling
    # convention), and it must not link rexruntime -- inside XEO3 the real
    # kernel and GPU are the emulator's, not ours. So none of LARECOMP_SOURCES
    # belongs in it.
    #
    # Sources come from a dedicated codegen run:
    #   rexglue codegen --xeo3 larecomp_xeo3_manifest.toml   -> generated_xeo3/
    # which also writes generated_xeo3/CMakeLists.txt. This drives that project.
    # rexglue 0.11 has no XEO3 target (rexglue_add_xeo3_dll_target is gone): the files larecomp_xeo3_manifest.toml and
    # larecomp_config_xeo3.toml stay for whoever picks it up again, with their own [rexcrt] table (a [shim] now).
    message(FATAL_ERROR "REXGLUE_ENABLE_XEO3_TARGET: the XEO3 DLL target is not part of rexglue 0.11")
else()
    if(LARECOMP_PUBLIC_ARCHIVE OR LARECOMP_PUBLIC_ARCHIVE_ONLY)
        larecomp_partition_sources(larecomp LARECOMP_SOURCES ${LARECOMP_SOURCES})
    endif()
    if(LARECOMP_PUBLIC_ARCHIVE_ONLY)
        add_library(larecomp STATIC ${LARECOMP_SOURCES})
        rexglue_apply_target_settings(larecomp)
        target_compile_definitions(larecomp PRIVATE REXGLUE_BUILD_CONFIG="$<CONFIG>")
        target_include_directories(larecomp PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
        target_link_libraries(larecomp PRIVATE rex::sdk)
    elseif(WIN32)
        # Compile the .rc so the app icon is embedded in the exe (not just copied
        # into assets/). The lowest-ID ICON in larecomp.rc is used by Explorer.
        #
        # Microsoft's rc.exe cannot parse the `# <line> "file"` markers that
        # clang -E emits, so CMake's cmake_llvm_rc wrapper fails a clean build
        # with "RC2019: expected preprocessor command, found '1'". llvm-rc
        # understands them, so prefer it when it sits beside the clang in use.
        # Must be set before enable_language(RC), and it is cached - delete the
        # build directory if switching toolchains.
        # Not with MinGW: there CMake drives windres (llvm-windres in llvm-mingw, which
        # preprocesses with Clang and calls llvm-rc itself), and llvm-rc alone does not
        # take windres' command line (-O coff).
        if(NOT CMAKE_RC_COMPILER AND NOT MINGW)
            get_filename_component(_larecomp_llvm_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
            find_program(LLVM_RC_EXECUTABLE NAMES llvm-rc HINTS "${_larecomp_llvm_bin}")
            if(LLVM_RC_EXECUTABLE)
                set(CMAKE_RC_COMPILER "${LLVM_RC_EXECUTABLE}" CACHE FILEPATH "" FORCE)
            endif()
        endif()
        enable_language(RC)

        # Keyboard key caps (src/keycaps/*.png) embedded in the exe, one RCDATA
        # per file named KEYCAP_<FILE NAME> (a.png -> KEYCAP_A, a_w.png ->
        # KEYCAP_A_W); keyboard_native.cpp reads them from there. The .rc is
        # regenerated whenever a PNG is added or removed.
        file(GLOB _larecomp_keycaps CONFIGURE_DEPENDS
             "${CMAKE_CURRENT_SOURCE_DIR}/src/keycaps/*.png")
        set(_larecomp_keycaps_rc "// Generated by CMakeLists.txt from src/keycaps/. Do not edit.\n")
        foreach(_cap ${_larecomp_keycaps})
            get_filename_component(_cap_name "${_cap}" NAME_WE)
            string(TOUPPER "${_cap_name}" _cap_name)
            string(APPEND _larecomp_keycaps_rc "KEYCAP_${_cap_name} RCDATA \"${_cap}\"\n")
        endforeach()
        file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/keycaps.rc"
             CONTENT "${_larecomp_keycaps_rc}" @ONLY)
        # The resource compiler does not report RCDATA inputs as dependencies,
        # so an edited PNG would not relink the exe without this.
        set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/keycaps.rc"
                                    PROPERTIES OBJECT_DEPENDS "${_larecomp_keycaps}")

        add_executable(larecomp WIN32 ${LARECOMP_SOURCES} src/larecomp.rc
                       "${CMAKE_CURRENT_BINARY_DIR}/keycaps.rc")
        # src/larecomp.rc embeds the application manifest (UTF-8 as the process code page), so the linker must not add
        # its own. Not a .manifest source: merging one needs a manifest tool that not every toolchain has.
        # CMake's link rule for clang++ says /MANIFEST:EMBED after every option a target can add, so the rule itself
        # is changed (it counts for this folder's other programs too, which then have no manifest; that is the same
        # to Windows as the default one for a 64-bit program). The option is for clang-cl and MSVC.
        if(NOT MINGW)
            string(REPLACE "/MANIFEST:EMBED" "/MANIFEST:NO" CMAKE_CXX_LINK_EXECUTABLE "${CMAKE_CXX_LINK_EXECUTABLE}")
            target_link_options(larecomp PRIVATE "LINKER:/MANIFEST:NO")
        endif()
        # The app icon (src/larecomp.ico, `1 ICON` in larecomp.rc): the resource compiler does not report ICON inputs as dependencies either,
        # so an edited icon would not rebuild the .rc without this. The same for MinGW (windres -> llvm-rc reads the same .rc).
        set_source_files_properties(src/larecomp.rc PROPERTIES
                                    OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/larecomp.ico;${CMAKE_CURRENT_SOURCE_DIR}/src/larecomp_version.h;${CMAKE_CURRENT_SOURCE_DIR}/src/larecomp.manifest")
    else()
        add_executable(larecomp ${LARECOMP_SOURCES})
    endif()

    # rexglue_setup_target links rex::sdk (rexbase, rexppc, rexxenos, rexkernel, rexxam, rexxbdm, rexapp), builds the
    # generated sources into larecomp_recompiled, and stages next to the exe the 12 provider modules (rexfilesystem, rexhid,
    # rexapu, rexui, rexgpu, rexxam, rexxbdm, and the drivers rexgpu-xenos-{d3d12,vulkan,null}, rexapu-sdl3, rexhid-{sdl3,
    # xinput}, rexui-sdl3) and shared SDL3. The Xenia GPU drivers are what gpu.driver = d3d12/vulkan loads (the XENIA
    # renderer); the default renderer is the driver compiled into the exe (native_gfx/nocp/nocp_driver.cpp).
    # EXCLUDE <name> drops a staged file (rexgpu-xenos-null is only a test driver); NO_COPY stages nothing.
    # The launcher's file lists and tools/prebuilt-local must follow the new set (R7 of the plan).
    if(NOT LARECOMP_PUBLIC_ARCHIVE_ONLY)
        rexglue_setup_target(larecomp)
        # SIMDe asks for vectorized loops that Clang cannot always do; the warning repeats on every
        # generated file.
        target_compile_options(larecomp_recompiled PRIVATE -Wno-pass-failed)
    endif()
    if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
        if(NOT LARECOMP_PUBLIC_ARCHIVE)
            target_sources(larecomp PRIVATE src/gpu/nrd_component.cpp)
        else()
            larecomp_require_archive_member(src/gpu/nrd_component.cpp)
        endif()
        target_link_libraries(larecomp PRIVATE ${CMAKE_DL_LIBS})
    endif()

    find_package(Python3 3.10 QUIET COMPONENTS Interpreter)
    if(NOT LARECOMP_PUBLIC_ARCHIVE_ONLY)
    set(_race_line_twin_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/race_line")
    # The header is optional: without Python the command writes only the stamp. Declare the header as a
    # byproduct only when it can be generated, so Ninja regenerates a missing header with Python and
    # does not wait forever for one without it.
    set(_race_line_twin_byproducts)
    if(Python3_Interpreter_FOUND)
        list(APPEND _race_line_twin_byproducts BYPRODUCTS "${_race_line_twin_dir}/race_line_twin_gen.h")
    endif()
    add_custom_command(
        OUTPUT "${_race_line_twin_dir}/race_line_twin.stamp"
        ${_race_line_twin_byproducts}
        COMMAND "${CMAKE_COMMAND}" "-DPYTHON=${Python3_EXECUTABLE}"
                "-DGENERATOR=${CMAKE_CURRENT_SOURCE_DIR}/tools/race_line_twin_gen.py"
                "-DINPUT_DIR=${REXGLUE_ENTRYPOINT_INCLUDE_DIR}"
                "-DOUTPUT_DIR=${_race_line_twin_dir}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/GenerateRaceLineTwin.cmake"
        DEPENDS larecomp_codegen "${REXGLUE_ENTRYPOINT_INCLUDE_DIR}/codegen.build.stamp"
                tools/race_line_twin_gen.py cmake/GenerateRaceLineTwin.cmake
        VERBATIM)
    add_custom_target(larecomp_race_line_twin
        DEPENDS "${_race_line_twin_dir}/race_line_twin.stamp")
    add_dependencies(larecomp larecomp_race_line_twin)
    target_include_directories(larecomp PRIVATE "${_race_line_twin_dir}")
    # The stamp also rebuilds this object when __has_include changes from false to true.
    set_property(SOURCE src/mc_engine/hooks/race_line.cpp APPEND PROPERTY
        OBJECT_DEPENDS "${_race_line_twin_dir}/race_line_twin.stamp")
    endif()

    # XT: both actions exist on this branch (GX --dump_settings_ui, MF --probe_machine): the install manifest lists them.
    set_target_properties(larecomp PROPERTIES LARECOMP_EXPORTS_SETTINGS_UI TRUE LARECOMP_PROBES_MACHINE TRUE)

    # BS-G: Record the SDK's own runtime list and the files produced below.
    if(NOT LARECOMP_PUBLIC_ARCHIVE_ONLY)
        include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuildIdentity.cmake")
        larecomp_generate_build_identity("${CMAKE_CURRENT_BINARY_DIR}/larecomp_build_id.h")
        if(WIN32)
            set_property(SOURCE src/larecomp.rc APPEND PROPERTY
                OBJECT_DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/larecomp_build_id.h")
        endif()
    endif()
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/InstallManifest.cmake")
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/ReadDeps.cmake")
    larecomp_read_kit(fidelityfx larecomp_fidelityfx_pins)
    larecomp_read_kit(streamline larecomp_streamline_pins)
    # The oldest launcher program that can set up this game version: min_launcher of launcher-recipe.json, the one place it is
    # edited. It goes to install-manifest.json and the --describe text (InstallManifest.cmake), to settings-ui.json
    # (settings_ui_data.h below) and to machine.json (a compile definition of machine_facts.cpp below). Empty = none.
    larecomp_recipe_min_launcher(LARECOMP_MIN_LAUNCHER)
    larecomp_stage(larecomp "$<TARGET_FILE_NAME:larecomp>" program)
    if(NOT LARECOMP_PUBLIC_ARCHIVE_ONLY)
        larecomp_stage_sdk_runtime(larecomp)
    endif()
    if(LARECOMP_PUBLIC_ARCHIVE)
        larecomp_stage_prebuilt_licences(larecomp)
    endif()

    # Third-party code that rexglue 0.10 installed for every program and 0.11 keeps private. Each is a submodule of
    # LARecomp (.gitmodules), pinned to the commit the 0.11 SDK itself pins (o1heap: the one the 0.10 SDK pinned).

    # o1heap (MIT, https://github.com/pavel-kirienko/o1heap, 3.0.0): the guest-visible object allocator of
    # native_gfx/guest/host_heap.cpp. It was the SDK target rex::o1heap up to 0.10 and is gone in 0.11 (the SDK uses tlsf
    # privately).
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/o1heap/o1heap/o1heap.c")
        message(FATAL_ERROR "thirdparty/o1heap is missing: git submodule update --init --recursive "
                            "(rexglue 0.11 no longer ships rex::o1heap)")
    endif()
    add_library(larecomp_o1heap STATIC thirdparty/o1heap/o1heap/o1heap.c)
    target_include_directories(larecomp_o1heap PUBLIC thirdparty/o1heap/o1heap)
    if(NOT LARECOMP_PUBLIC_ARCHIVE)
        target_link_libraries(larecomp PRIVATE larecomp_o1heap)
    endif()

    # toml++ (MIT, https://github.com/marzer/tomlplusplus, v3.4.0): header only, `#include <toml++/toml.hpp>` in
    # achievement_metadata.cpp, mc_engine/string_dumper.cpp and settings/larecomp_settings.cpp. Another copy than the SDK's
    # (which parses its own config files inside its libraries) is no clash: the SDK's headers do not expose a toml++ type.
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/tomlplusplus/include/toml++/toml.hpp")
        message(FATAL_ERROR "thirdparty/tomlplusplus is missing: git submodule update --init --recursive "
                            "(rexglue 0.11 no longer installs toml++)")
    endif()
    add_library(larecomp_tomlplusplus INTERFACE)
    target_include_directories(larecomp_tomlplusplus SYSTEM INTERFACE
        "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/tomlplusplus/include")
    target_link_libraries(larecomp PRIVATE larecomp_tomlplusplus)

    add_executable(larecomp_vinyl_import_test EXCLUDE_FROM_ALL src/mc_engine/hooks/vinyl_import_test.cpp)
    target_link_libraries(larecomp_vinyl_import_test PRIVATE larecomp_tomlplusplus)
    target_compile_features(larecomp_vinyl_import_test PRIVATE cxx_std_20)

    # Exercise the texture replacement index with the one-session switch.
    add_executable(larecomp_texture_mods_entry_test EXCLUDE_FROM_ALL
        src/gpu/texture_mods_entry_test.cpp src/gpu/texture_mods.cpp
        src/settings/larecomp_settings.cpp)
    target_include_directories(larecomp_texture_mods_entry_test PRIVATE src thirdparty/plume)
    set_target_properties(larecomp_texture_mods_entry_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-texture-mods")
    target_link_libraries(larecomp_texture_mods_entry_test PRIVATE rex::base larecomp_tomlplusplus)
    rexglue_link_host_allocator(larecomp_texture_mods_entry_test)

    # Exercise the mod-data entry points with the one-session switch.
    add_executable(larecomp_mod_data_entry_test EXCLUDE_FROM_ALL
        src/mc_engine/modloader/features/mod_data_entry_test.cpp
        src/mc_engine/modloader/features/mod_data.cpp
        src/settings/larecomp_settings.cpp)
    target_include_directories(larecomp_mod_data_entry_test PRIVATE src)
    set_target_properties(larecomp_mod_data_entry_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-mod-data")
    target_link_libraries(larecomp_mod_data_entry_test PRIVATE rex::base larecomp_tomlplusplus)
    rexglue_link_host_allocator(larecomp_mod_data_entry_test)

    # Exercise texture dumping with the one-session switch.
    add_executable(larecomp_texture_dump_entry_test EXCLUDE_FROM_ALL
        src/mc_engine/core/texture_dump_entry_test.cpp
        src/mc_engine/core/texture_dump.cpp
        src/settings/larecomp_settings.cpp)
    target_include_directories(larecomp_texture_dump_entry_test PRIVATE src)
    target_link_libraries(larecomp_texture_dump_entry_test PRIVATE rex::xenos rex::base larecomp_tomlplusplus)
    rexglue_link_host_allocator(larecomp_texture_dump_entry_test)

    # Exercise city-pack requests with and without mod sources.
    add_executable(larecomp_city_pack_mods_entry_test EXCLUDE_FROM_ALL
        src/bootprogress/city_pack_mods_entry_test.cpp
        src/settings/larecomp_settings.cpp)
    target_include_directories(larecomp_city_pack_mods_entry_test PRIVATE src)
    target_link_libraries(larecomp_city_pack_mods_entry_test PRIVATE rex::base larecomp_tomlplusplus)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(larecomp_city_pack_mods_entry_test PRIVATE -ffunction-sections -fdata-sections)
    elseif(MSVC)
        target_compile_options(larecomp_city_pack_mods_entry_test PRIVATE /Gy)
    endif()
    if(WIN32)
        target_link_options(larecomp_city_pack_mods_entry_test PRIVATE "LINKER:/OPT:REF")
    else()
        target_link_options(larecomp_city_pack_mods_entry_test PRIVATE "LINKER:--gc-sections")
    endif()
    rexglue_link_host_allocator(larecomp_city_pack_mods_entry_test)

    # Real registry and config I/O with no game or GPU. The test's save and read
    # phases run in separate processes, just like closing and reopening the game.
    add_executable(larecomp_preset_roundtrip_test EXCLUDE_FROM_ALL
        src/gpu/gfx_preset_roundtrip_test.cpp src/gpu/gfx_preset_apply.cpp
        src/mc_engine/core/config_save.cpp src/profile/larecomp_profile_store.cpp
        src/settings/larecomp_settings.cpp)
    target_include_directories(larecomp_preset_roundtrip_test PRIVATE src)
    target_link_libraries(larecomp_preset_roundtrip_test PRIVATE rex::base larecomp_tomlplusplus)
    rexglue_link_host_allocator(larecomp_preset_roundtrip_test)

    # The official server's address at every layer of the real registry (server_alias_game.cpp), with a made-up look-up.
    add_executable(larecomp_server_alias_settings_test EXCLUDE_FROM_ALL
        src/mc_engine/online/server_alias_settings_test.cpp src/mc_engine/online/server_alias_game.cpp
        src/mc_engine/core/config_save.cpp src/profile/larecomp_profile_store.cpp
        src/settings/larecomp_settings.cpp)
    target_include_directories(larecomp_server_alias_settings_test PRIVATE src)
    target_link_libraries(larecomp_server_alias_settings_test PRIVATE rex::base larecomp_tomlplusplus)
    if(WIN32)
        target_link_libraries(larecomp_server_alias_settings_test PRIVATE ws2_32)
    endif()
    rexglue_link_host_allocator(larecomp_server_alias_settings_test)

    # Embed the same rule overlays the settings UI exporter reads.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS src/settings/ui_rules.toml)
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/settings/ui_rules.toml" LARECOMP_PAUSE_MENU_RULES)
    configure_file(src/settings/ui_expr_data.h.in ui_expr_data.h @ONLY)
    target_include_directories(larecomp PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

    # GX: embed game-authored UI metadata so a staged executable can dump it on its own.
    set(GX_UI_RULES "")
    set(_gx_rules "${CMAKE_CURRENT_SOURCE_DIR}/src/settings/ui_rules.toml")
    if(EXISTS "${_gx_rules}")
        file(READ "${_gx_rules}" GX_UI_RULES)
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        src/settings/ui_text.toml src/settings/launcher_rows.toml src/settings_ui/phase_a.toml "${_gx_rules}")
    file(READ src/settings/ui_text.toml GX_UI_TEXT)
    file(READ src/settings/launcher_rows.toml GX_LAUNCHER_ROWS)
    file(READ src/settings_ui/phase_a.toml GX_PHASE_A)
    set(GX_MIN_LAUNCHER "${LARECOMP_MIN_LAUNCHER}")
    configure_file(src/settings_ui/ui_data.h.in settings_ui_data.h @ONLY)
    target_include_directories(larecomp PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

    add_executable(larecomp_sdk_modules_test EXCLUDE_FROM_ALL
        src/sdk_modules_test.cpp src/native_gfx/nocp/nocp_driver.cpp src/settings/larecomp_settings.cpp)
    target_compile_features(larecomp_sdk_modules_test PRIVATE cxx_std_23)
    target_include_directories(larecomp_sdk_modules_test PRIVATE src)
    target_link_libraries(larecomp_sdk_modules_test PRIVATE rex::sdk larecomp_tomlplusplus)
    rexglue_link_host_allocator(larecomp_sdk_modules_test)

    add_executable(larecomp_settings_ui_test EXCLUDE_FROM_ALL
        src/settings_ui/export_test.cpp src/settings_ui/export.cpp src/os/file_replace.cpp)
    target_compile_features(larecomp_settings_ui_test PRIVATE cxx_std_23)
    target_include_directories(larecomp_settings_ui_test PRIVATE src)
    target_link_libraries(larecomp_settings_ui_test PRIVATE larecomp_tomlplusplus)

    add_executable(larecomp_keyboard_capture_events_test EXCLUDE_FROM_ALL
        src/mc_engine/menus/keyboard_capture_events_test.cpp)
    target_include_directories(larecomp_keyboard_capture_events_test PRIVATE src)
    target_link_libraries(larecomp_keyboard_capture_events_test PRIVATE rex::sdk)
    rexglue_link_host_allocator(larecomp_keyboard_capture_events_test)

    # Exercise the actual debug-page rows through the settings catalog exporter.
    add_executable(larecomp_debug_renderer_catalog_test EXCLUDE_FROM_ALL
        src/settings_ui/debug_renderer_catalog_test.cpp src/settings_ui/export.cpp src/os/file_replace.cpp
        src/mc_engine/menus/debug_menu_pages.cpp)
    target_compile_features(larecomp_debug_renderer_catalog_test PRIVATE cxx_std_23)
    target_include_directories(larecomp_debug_renderer_catalog_test PRIVATE src)
    target_compile_definitions(larecomp_debug_renderer_catalog_test PRIVATE LARECOMP_HAS_GPU)
    target_link_libraries(larecomp_debug_renderer_catalog_test PRIVATE rex::sdk larecomp_tomlplusplus)
    rexglue_link_host_allocator(larecomp_debug_renderer_catalog_test)
    if(MSVC)
        target_compile_options(larecomp_debug_renderer_catalog_test PRIVATE /Gy /Gw)
        target_link_options(larecomp_debug_renderer_catalog_test PRIVATE /OPT:REF)
    elseif(WIN32)
        target_compile_options(larecomp_debug_renderer_catalog_test PRIVATE -ffunction-sections -fdata-sections)
        target_link_options(larecomp_debug_renderer_catalog_test PRIVATE -Wl,/OPT:REF)
    elseif(APPLE)
        target_compile_options(larecomp_debug_renderer_catalog_test PRIVATE -ffunction-sections -fdata-sections)
        target_link_options(larecomp_debug_renderer_catalog_test PRIVATE -Wl,-dead_strip)
    else()
        target_compile_options(larecomp_debug_renderer_catalog_test PRIVATE -ffunction-sections -fdata-sections)
        target_link_options(larecomp_debug_renderer_catalog_test PRIVATE -Wl,--gc-sections)
    endif()

    # SDL3: LARecomp calls it itself (the controller list, the pad's rumble and hints). One SDL in the process, the SDK's.
    # The SDK has the target SDL3::SDL3-shared in both layouts, and it is what the SDK's own staging of SDL3 tests
    # (_rexglue_stage_sdl): a REXSDK_DIR build gets it from thirdparty/sdl3 (add_subdirectory), a package gets it from SDL3's own
    # config file, which rexglueConfig.cmake finds with find_dependency(SDL3 CONFIG) (Windows: <prefix>/cmake/SDL3Config.cmake,
    # Linux: <prefix>/lib/cmake/SDL3/SDL3Config.cmake). It carries the headers, the import library (SDL3.lib) or the library and its
    # soname (libSDL3.so.0 on Linux), wherever the SDK put them.
    add_library(larecomp_sdl3 INTERFACE)
    # The exe's SDL IS the SDK's here (the 0.10 line had a second, static copy in the exe on Windows): the exe's SDL code
    # (wheel layer, dialogs' pad reader) then leaves the pad drivers and the events on and talks to the SDK's driver, as it does
    # on Linux. See src/mc_engine/input/sdl_instance.h.
    target_compile_definitions(larecomp_sdl3 INTERFACE LARECOMP_SHARED_SDL=1)
    if(TARGET SDL3::SDL3-shared)
        target_link_libraries(larecomp_sdl3 INTERFACE SDL3::SDL3-shared)
    else()
        # A package that exports no SDL3 target: look in the install tree it came from (rexglue_DIR is <prefix>/lib/cmake/rexglue)
        # and in the prefixes the build was given. Linux: the dev link libSDL3.so, else the library by its soname (libSDL3.so.0): a
        # kit that stages only the soname still links.
        set(_larecomp_sdl3_hints ${CMAKE_PREFIX_PATH})
        if(rexglue_DIR)
            list(APPEND _larecomp_sdl3_hints "${rexglue_DIR}/../../..")
        endif()
        find_path(LARECOMP_SDL3_INCLUDE_DIR SDL3/SDL.h HINTS ${_larecomp_sdl3_hints} PATH_SUFFIXES include NO_DEFAULT_PATH)
        find_library(LARECOMP_SDL3_LIBRARY NAMES SDL3 libSDL3.so.0 HINTS ${_larecomp_sdl3_hints}
                     PATH_SUFFIXES lib lib64 NO_DEFAULT_PATH)
        if(NOT LARECOMP_SDL3_INCLUDE_DIR OR NOT LARECOMP_SDL3_LIBRARY)
            message(FATAL_ERROR "SDL3 not found: there is no target SDL3::SDL3-shared and the SDK install has no include/SDL3/SDL.h "
                                "with lib/SDL3.lib or lib/libSDL3.so (searched: ${_larecomp_sdl3_hints}). A build from the SDK's "
                                "sources (-DREXSDK_DIR=...) or an installed SDK (-DCMAKE_PREFIX_PATH=...) brings it with it.")
        endif()
        target_include_directories(larecomp_sdl3 INTERFACE "${LARECOMP_SDL3_INCLUDE_DIR}")
        target_link_libraries(larecomp_sdl3 INTERFACE "${LARECOMP_SDL3_LIBRARY}")
    endif()
    target_link_libraries(larecomp PRIVATE larecomp_sdl3)
    # The wheel thread with a fake wheel of two and three devices (SDL's virtual joysticks, a made-up DirectInput reader):
    # the setup, driving with the saved profile, pulling the pedals out. No wheel, window or game. io_test/ stands in for
    # the settings and the log, and the virtual joysticks are made to count as real ones.
    #   cmake --build <build dir> --target larecomp_wheel_io_test, then run <build dir>/larecomp_wheel_io_test (exit 0 = passed).
    add_executable(larecomp_wheel_io_test EXCLUDE_FROM_ALL
        src/mc_engine/wheel/wheel_input.cpp
        src/mc_engine/wheel/wheel_io_test.cpp)
    target_include_directories(larecomp_wheel_io_test BEFORE PRIVATE src/mc_engine/wheel/io_test src/mc_engine/wheel src)
    target_compile_definitions(larecomp_wheel_io_test PRIVATE SDL_IsJoystickVirtual=TestIsVirtual SDL_GetJoystickPathForID=TestPath)
    target_link_libraries(larecomp_wheel_io_test PRIVATE larecomp_sdl3)
    # The same source, for the wheels that are listed twice, look the same or stay silent.
    add_executable(larecomp_wheel_twin_test EXCLUDE_FROM_ALL
        src/mc_engine/wheel/wheel_input.cpp
        src/mc_engine/wheel/wheel_io_test.cpp)
    target_include_directories(larecomp_wheel_twin_test BEFORE PRIVATE src/mc_engine/wheel/io_test src/mc_engine/wheel src)
    target_compile_definitions(larecomp_wheel_twin_test PRIVATE SDL_IsJoystickVirtual=TestIsVirtual SDL_GetJoystickPathForID=TestPath
        LARECOMP_WHEEL_TWIN_TEST)
    target_link_libraries(larecomp_wheel_twin_test PRIVATE larecomp_sdl3)

    # wheel_ffb_engine_test runs the force feedback engine on a made-up wheel, with the same stand-ins.
    #   cmake --build <build dir> --target larecomp_wheel_ffb_engine_test, then run it (exit 0 = passed).
    add_executable(larecomp_wheel_ffb_engine_test EXCLUDE_FROM_ALL
        src/mc_engine/wheel/wheel_ffb.cpp
        src/mc_engine/wheel/wheel_ffb_engine_test.cpp)
    target_include_directories(larecomp_wheel_ffb_engine_test BEFORE PRIVATE src/mc_engine/wheel/io_test src/mc_engine/wheel src)
    target_compile_definitions(larecomp_wheel_ffb_engine_test PRIVATE WHEEL_TEST_KEEPS_LOG)
    if(WIN32)
        target_link_libraries(larecomp_wheel_ffb_engine_test PRIVATE dinput8 dxguid ole32 user32)
    endif()

    if(NOT LARECOMP_PUBLIC_ARCHIVE_ONLY)
    # libmspack (LGPL-2.1, https://github.com/kyz/libmspack, v1.12): lzxd.c only, the LZX decoder of the modloader's
    # xcompress.cpp (the game's XCompress streams). It was reached as rex/system/lzx.h up to 0.10; in 0.11 the SDK's LZX
    # code (src/filesystem/lzx.cpp) is private to rexfilesystem, so LARecomp builds the decoder itself, as the SDK does
    # (-w: third-party C). The headers (mspack.h, lzx.h) are visible to xcompress.cpp alone: their names are too generic for
    # the include path of every source.
    set(LARECOMP_MSPACK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/libmspack/libmspack/mspack")
    if(NOT EXISTS "${LARECOMP_MSPACK_DIR}/lzxd.c")
        message(FATAL_ERROR "thirdparty/libmspack is missing: git submodule update --init --recursive "
                            "(rexglue 0.11 no longer exposes its LZX decoder)")
    endif()
    # lzxd.c is LGPL-2.1 (only): it is a shared library of its own (larecomp_mspack.dll / .so next to the executable), not
    # linked into larecomp, so a player can replace it with a build of their own as the license asks. Its license goes with
    # every build, next to the library: LICENSES/larecomp_mspack_license.txt (the LGPL-2.1 text) and
    # LICENSES/larecomp_mspack_notice.txt (what it is, its version, where the source is, that it can be replaced) are copied
    # to the library's folder after it is linked. Whatever packages the executable's folder (the launcher's staging, an AppImage)
    # has to carry the library and both files; keep the notice's version line the same as the submodule's commit.
    set(LARECOMP_MSPACK_NOTICES larecomp_mspack_notice.txt larecomp_mspack_license.txt)
    foreach(_larecomp_mspack_notice IN LISTS LARECOMP_MSPACK_NOTICES)
        if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/LICENSES/${_larecomp_mspack_notice}")
            message(FATAL_ERROR "LICENSES/${_larecomp_mspack_notice} is missing: larecomp_mspack is LGPL-2.1 and its notice "
                                "goes with the library in every build")
        endif()
    endforeach()
    add_library(larecomp_mspack SHARED "${LARECOMP_MSPACK_DIR}/lzxd.c")
    set_target_properties(larecomp_mspack PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
    target_include_directories(larecomp_mspack PRIVATE "${LARECOMP_MSPACK_DIR}")
    target_compile_options(larecomp_mspack PRIVATE -w)
    # BS-G: The library and its notices are produced beside the executable.
    larecomp_stage(larecomp_mspack "$<TARGET_FILE_NAME:larecomp_mspack>" dll)
    foreach(_larecomp_mspack_notice IN LISTS LARECOMP_MSPACK_NOTICES)
        larecomp_stage(larecomp_mspack "${_larecomp_mspack_notice}" licence
            SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSES/${_larecomp_mspack_notice}"
            LICENCE_FOR "$<TARGET_FILE_NAME:larecomp_mspack>")
    endforeach()
    set_source_files_properties(src/mc_engine/modloader/xcompress.cpp PROPERTIES
        INCLUDE_DIRECTORIES "${LARECOMP_MSPACK_DIR}")
    target_link_libraries(larecomp PRIVATE larecomp_mspack)

    # What the game maps of a resource flag (src/mc_engine/modloader/rsc5_placement.h: the chunks its table holds for each segment, and the sizes it
    # maps in full), that the sizes the encoder and the packer write are ones it maps in full, how the fixup log reads the game's chunk table
    # (fixup_table.h), and the mod loader's repair of a resource the game would map short (placement_repair.h, with the writer's resource gate in
    # rpf3.cpp), have a check that needs no game. `--plant NAME` (chunk-per-bit, old-encoder, old-build, old-logger, repair-flag, repair-front) runs
    # it on a wrong version of one of them and must fail. It builds the LZX decoder the way larecomp does, from the same source, here and not
    # beside the other tests because the decoder's folder is only known in this block:
    #   cmake --build <build dir> --target larecomp_rsc5_placement_test, then run <build dir>/larecomp_rsc5_placement_test (exit 0 = passed).
    add_executable(larecomp_rsc5_placement_test EXCLUDE_FROM_ALL
        src/mc_engine/modloader/rsc5_placement_test.cpp
        src/mc_engine/modloader/placement_repair.cpp
        src/mc_engine/modloader/rsc5.cpp
        src/mc_engine/modloader/rpf3.cpp
        src/mc_engine/modloader/aes256.cpp
        src/mc_engine/modloader/lzx_encode.cpp
        src/mc_engine/modloader/objmesh.cpp
        src/mc_engine/modloader/texture.cpp
        src/mc_engine/modloader/xcompress.cpp
        "${LARECOMP_MSPACK_DIR}/lzxd.c")
    target_include_directories(larecomp_rsc5_placement_test PRIVATE src/mc_engine/modloader)
    # The memory a wheel gives back (rsc5_compact.h): larecomp_rsc5_compact_test, exit 0 = passed.
    add_executable(larecomp_rsc5_compact_test EXCLUDE_FROM_ALL
        src/mc_engine/modloader/rsc5_compact_test.cpp
        src/mc_engine/modloader/rsc5_compact.cpp
        src/mc_engine/modloader/rsc5.cpp
        src/mc_engine/modloader/lzx_encode.cpp
        src/mc_engine/modloader/objmesh.cpp
        src/mc_engine/modloader/texture.cpp
        src/mc_engine/modloader/xcompress.cpp
        "${LARECOMP_MSPACK_DIR}/lzxd.c")
    target_include_directories(larecomp_rsc5_compact_test PRIVATE src/mc_engine/modloader)
    # The initial guest mount hook and the archive-origin count, with guest memory simulated.
    add_executable(larecomp_archive_mount_entry_test EXCLUDE_FROM_ALL
        src/mc_engine/modloader/archive_mount_entry_test.cpp
        src/mc_engine/modloader/archive_mount.cpp
        src/mc_engine/hooks/mods.cpp
        src/mc_engine/modloader/rpf3.cpp
        src/mc_engine/modloader/placement_repair.cpp
        src/mc_engine/modloader/rsc5.cpp
        src/mc_engine/modloader/aes256.cpp
        src/mc_engine/modloader/lzx_encode.cpp
        src/mc_engine/modloader/objmesh.cpp
        src/mc_engine/modloader/texture.cpp
        src/mc_engine/modloader/xcompress.cpp
        "${LARECOMP_MSPACK_DIR}/lzxd.c")
    target_include_directories(larecomp_archive_mount_entry_test PRIVATE src src/mc_engine/modloader)
    target_link_libraries(larecomp_archive_mount_entry_test PRIVATE rex::base)
    rexglue_link_host_allocator(larecomp_archive_mount_entry_test)

    # Exercise the archive build entry point with both session choices.
    add_executable(larecomp_archive_build_entry_test EXCLUDE_FROM_ALL
        src/mc_engine/modloader/archive_build_entry_test.cpp
        src/mc_engine/modloader/archive_build.cpp
        src/settings/larecomp_settings.cpp)
    target_include_directories(larecomp_archive_build_entry_test PRIVATE src)
    target_link_libraries(larecomp_archive_build_entry_test PRIVATE rex::base larecomp_tomlplusplus)
    rexglue_link_host_allocator(larecomp_archive_build_entry_test)
    set_source_files_properties("${LARECOMP_MSPACK_DIR}/lzxd.c" PROPERTIES
        INCLUDE_DIRECTORIES "${LARECOMP_MSPACK_DIR}" COMPILE_OPTIONS "-w")
    endif()

    # No GTK: the ISO installer and the save importer ask the SDK's file dialog (SDL3's: the xdg desktop portal, then zenity) on Linux and show a
    # box to type the path in where neither answers (src/os/file_pick.h). The game links no GTK and needs no GTK development files to build.

    # The Plume renderer, src/gpu.
    # Every backend the platform has is built in -- D3D12 and Vulkan on Windows,
    # Vulkan elsewhere -- and the SDK's graphics_backend cvar picks one at
    # startup; the host shaders are compiled once per
    # backend format. Plume itself is the submodule thirdparty/plume: the
    # project's fork (mzzvxm/plume, branch larecomp) of the zolaware revision
    # reblue ships (SDL3 Vulkan path, fill mode, R11G11B10/D24S8), plus the
    # teardown leak fixes. FetchDxcHost.cmake selects the shader pack builder's
    # DXC release for the host shaders: the pinned release, and a configure that
    # cannot get it (a failed download, or an archive or folder named and not there)
    # stops. The older compiler of thirdparty/dxc-bin is used only for a developer who
    # sets LARECOMP_DXC_ALLOW_BUNDLED; otherwise dxc-bin supplies the headers.
    # On Linux it renders through Vulkan.
    option(LARECOMP_GPU "Build the Plume renderer (src/gpu)" ON)
    if(LARECOMP_GPU)
        if(WIN32)
            set(LARECOMP_GPU_BACKENDS D3D12 VULKAN)
        elseif(APPLE)
            set(LARECOMP_GPU_BACKENDS METAL)
        else()
            set(LARECOMP_GPU_BACKENDS VULKAN)
        endif()
        foreach(_larecomp_gpu_dep plume/plume_render_interface.h dxc-bin/CMakeLists.txt)
            if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty/${_larecomp_gpu_dep}")
                message(FATAL_ERROR "thirdparty/${_larecomp_gpu_dep} is missing: "
                                    "git submodule update --init --recursive")
            endif()
        endforeach()
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            # Plume builds the Vulkan surface through the SDK's SDL3 window.
            set(PLUME_SDL_VULKAN_ENABLED ON CACHE BOOL "" FORCE)
        endif()
        add_subdirectory(thirdparty/plume EXCLUDE_FROM_ALL)
        # Defines DIRECTX_DXC_TOOL. Skipped if something else already brought
        # the same dxc-bin in (an in-tree XenosRecomp carries it too).
        if(NOT TARGET Microsoft::DirectXShaderCompiler)
            add_subdirectory(thirdparty/dxc-bin EXCLUDE_FROM_ALL)
        endif()
        include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/FetchDxcHost.cmake")
        # AMD's FidelityFX SDK (2.4.0 or later, the folder that holds Kits/): the headers the temporal
        # upscaler's backend (src/gpu/temporal_ffx.h) is compiled with, and the signed DLLs and the
        # licence copied next to the exe below. By default the pinned 2.4.0 files are fetched into the
        # build folder and checked (cmake/FetchFidelityFX.cmake); LARECOMP_FFX_SDK_DIR names a local
        # SDK instead, LARECOMP_FFX_FETCH=OFF with it unset builds without FSR. Read-only: nothing
        # from the SDK is built or run here.
        set(LARECOMP_FFX_SDK_DIR "" CACHE PATH
            "AMD FidelityFX SDK (the folder holding Kits/FidelityFX); empty builds without FSR")
        option(LARECOMP_FFX_FETCH "Fetch the pinned FidelityFX SDK 2.4.0 files when LARECOMP_FFX_SDK_DIR is unset" ON)
        # The fetch runs at every configure (it only hashes what is there), so a new pin or a new file
        # reaches a build folder that was configured before. A fetched folder that an earlier configure
        # left in the cache counts as unset.
        string(FIND "${LARECOMP_FFX_SDK_DIR}" "${CMAKE_BINARY_DIR}/_deps/" _larecomp_ffx_fetched_before)
        if(_larecomp_ffx_fetched_before EQUAL 0)
            set(LARECOMP_FFX_SDK_DIR "" CACHE PATH
                "AMD FidelityFX SDK (the folder holding Kits/FidelityFX); empty builds without FSR" FORCE)
        endif()
        if(NOT LARECOMP_FFX_SDK_DIR AND LARECOMP_FFX_FETCH AND WIN32)
            include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/FetchFidelityFX.cmake")
        endif()
        if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
            include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/FetchFidelityFXLinux.cmake")
        endif()
        set(LARECOMP_FFX_KIT "")
        if(LARECOMP_FFX_SDK_DIR AND WIN32)
            foreach(_larecomp_ffx_candidate "${LARECOMP_FFX_SDK_DIR}/Kits/FidelityFX"
                                            "${LARECOMP_FFX_SDK_DIR}")
                if(EXISTS "${_larecomp_ffx_candidate}/api/include/ffx_api.h" AND
                   EXISTS "${_larecomp_ffx_candidate}/upscalers/include/ffx_upscale.h")
                    set(LARECOMP_FFX_KIT "${_larecomp_ffx_candidate}")
                    break()
                endif()
            endforeach()
            if(NOT LARECOMP_FFX_KIT)
                message(WARNING "LARECOMP_FFX_SDK_DIR=${LARECOMP_FFX_SDK_DIR} holds no "
                                "Kits/FidelityFX/api/include/ffx_api.h: building without FSR")
            else()
                message(STATUS "larecomp: FidelityFX upscalers from ${LARECOMP_FFX_KIT}")
                # Frame generation (src/gpu/frame_generation_ffx.h) needs the same SDK's frame generation
                # header: a local checkout without it builds without frame generation.
                if(EXISTS "${LARECOMP_FFX_KIT}/framegeneration/include/ffx_framegeneration.h")
                    set(LARECOMP_FFX_HAS_FRAMEGENERATION ON)
                    message(STATUS "larecomp: FidelityFX frame generation from ${LARECOMP_FFX_KIT}")
                else()
                    set(LARECOMP_FFX_HAS_FRAMEGENERATION OFF)
                    message(STATUS "larecomp: no FidelityFX frame generation header in ${LARECOMP_FFX_KIT}: "
                                    "building without frame generation")
                endif()
                # AMD FSR Ray Regeneration (src/gpu/ray_regen.h): the denoiser header of the same SDK (2.4.0); a local checkout without it builds without it.
                if(EXISTS "${LARECOMP_FFX_KIT}/denoisers/include/ffx_denoiser.h")
                    set(LARECOMP_FFX_HAS_DENOISER ON)
                    message(STATUS "larecomp: FidelityFX denoiser (FSR Ray Regeneration) from ${LARECOMP_FFX_KIT}")
                else()
                    set(LARECOMP_FFX_HAS_DENOISER OFF)
                    message(STATUS "larecomp: no FidelityFX denoiser header in ${LARECOMP_FFX_KIT}: building without FSR Ray Regeneration")
                endif()
            endif()
        endif()
        # NVIDIA's Streamline SDK (2.14.16, the folder that holds include/ and bin/x64/): the headers
        # the DLSS backend (src/gpu/temporal_dlss.h) is compiled with, and the production DLLs and
        # licence files copied next to the exe below. Nothing of it is committed: by default the
        # pinned release is fetched into the build folder and every file checked
        # (cmake/FetchStreamline.cmake); LARECOMP_STREAMLINE_DIR names an unpacked SDK instead,
        # LARECOMP_STREAMLINE_ZIP a local copy of the release zip, LARECOMP_DLSS_FETCH=OFF with
        # neither builds without DLSS. Nothing is linked: the DLL is opened at run time.
        set(LARECOMP_STREAMLINE_DIR "" CACHE PATH
            "NVIDIA Streamline SDK (the folder holding include/ and bin/x64/); empty builds without DLSS")
        set(LARECOMP_STREAMLINE_ZIP "" CACHE FILEPATH
            "A local copy of streamline-sdk-v2.14.16.zip, used instead of the download")
        option(LARECOMP_DLSS_FETCH "Fetch the pinned DLSS SDK files (Streamline on Windows, NGX on Linux)" ON)
        # As FidelityFX's above: checked at every configure; a fetched folder left in the cache counts as unset.
        string(FIND "${LARECOMP_STREAMLINE_DIR}" "${CMAKE_BINARY_DIR}/_deps/" _larecomp_sl_fetched_before)
        if(_larecomp_sl_fetched_before EQUAL 0)
            set(LARECOMP_STREAMLINE_DIR "" CACHE PATH
                "NVIDIA Streamline SDK (the folder holding include/ and bin/x64/); empty builds without DLSS" FORCE)
        endif()
        if(NOT LARECOMP_STREAMLINE_DIR AND LARECOMP_DLSS_FETCH AND WIN32)
            include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/FetchStreamline.cmake")
        endif()
        set(LARECOMP_STREAMLINE_KIT "")
        if(LARECOMP_STREAMLINE_DIR AND WIN32)
            if(EXISTS "${LARECOMP_STREAMLINE_DIR}/include/sl.h" AND
               EXISTS "${LARECOMP_STREAMLINE_DIR}/include/sl_dlss.h" AND
               EXISTS "${LARECOMP_STREAMLINE_DIR}/bin/x64/sl.interposer.dll")
                set(LARECOMP_STREAMLINE_KIT "${LARECOMP_STREAMLINE_DIR}")
                message(STATUS "larecomp: DLSS (Streamline) from ${LARECOMP_STREAMLINE_KIT}")
            else()
                message(WARNING "LARECOMP_STREAMLINE_DIR=${LARECOMP_STREAMLINE_DIR} holds no include/sl.h, "
                                "include/sl_dlss.h and bin/x64/sl.interposer.dll: building without DLSS")
            endif()
        endif()
        # DLSS Frame Generation (src/gpu/dlss_frame_generation.h) needs the headers of the frame generation,
        # Reflex and PC latency plugins and their DLLs: an unpacked SDK folder without them builds DLSS Super
        # Resolution only (the fetched files above always carry them).
        set(LARECOMP_STREAMLINE_HAS_FRAMEGEN OFF)
        if(LARECOMP_STREAMLINE_KIT)
            set(_larecomp_sl_fg_ok ON)
            larecomp_kit_group_files("${larecomp_streamline_pins}" frame_generation _larecomp_sl_fg_files)
            foreach(_larecomp_sl_fg_file IN LISTS _larecomp_sl_fg_files)
                if(NOT EXISTS "${LARECOMP_STREAMLINE_KIT}/${_larecomp_sl_fg_file}")
                    set(_larecomp_sl_fg_ok OFF)
                endif()
            endforeach()
            if(_larecomp_sl_fg_ok)
                set(LARECOMP_STREAMLINE_HAS_FRAMEGEN ON)
                message(STATUS "larecomp: DLSS frame generation (Streamline sl.dlss_g, sl.reflex, sl.pcl)")
            else()
                message(STATUS "larecomp: the Streamline folder lacks the frame generation, Reflex or PC latency "
                                "files: building DLSS without frame generation")
            endif()
            unset(_larecomp_sl_fg_ok)
        endif()
        # DLSS Ray Reconstruction (src/gpu/dlss_rr_rules.h) needs the header of its plugin and the plugin with its network. An unpacked SDK folder
        # without them builds DLSS without RR (the fetched files above carry them).
        set(LARECOMP_STREAMLINE_HAS_RR OFF)
        if(LARECOMP_STREAMLINE_KIT)
            set(_larecomp_sl_rr_ok ON)
            larecomp_kit_group_files("${larecomp_streamline_pins}" ray_reconstruction _larecomp_sl_rr_files)
            foreach(_larecomp_sl_rr_file IN LISTS _larecomp_sl_rr_files)
                if(NOT EXISTS "${LARECOMP_STREAMLINE_KIT}/${_larecomp_sl_rr_file}")
                    set(_larecomp_sl_rr_ok OFF)
                endif()
            endforeach()
            if(_larecomp_sl_rr_ok)
                set(LARECOMP_STREAMLINE_HAS_RR ON)
                message(STATUS "larecomp: DLSS Ray Reconstruction (Streamline sl.dlss_d)")
            else()
                message(STATUS "larecomp: the Streamline folder lacks the Ray Reconstruction files: building DLSS without Ray Reconstruction")
            endif()
            unset(_larecomp_sl_rr_ok)
        endif()
        set(LARECOMP_XESS_KIT "")
        if(WIN32)
            option(LARECOMP_XESS_FETCH "Build with the pinned Intel XeSS SDK (fetch it when no local ZIP is set)" ON)
            set(LARECOMP_XESS_ZIP "" CACHE FILEPATH
                "Official Intel XeSS SDK ZIP to verify and use instead of downloading")
            if(LARECOMP_XESS_FETCH)
                include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/FetchXess.cmake")
                set(_larecomp_xess_zip "${LARECOMP_XESS_ZIP}")
                if(NOT _larecomp_xess_zip)
                    # Also support warm build trees whose build driver can only pass environment variables.
                    set(_larecomp_xess_zip "$ENV{LARECOMP_XESS_ZIP}")
                endif()
                larecomp_fetch_xess("${_larecomp_xess_zip}" LARECOMP_XESS_KIT)
            endif()
        endif()

        # Linux DLSS uses the pinned x86-64 NGX kit.
        set(LARECOMP_DLSS_LINUX_KIT "")
        if(LARECOMP_DLSS_FETCH AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
           CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
            include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/FetchDlssLinux.cmake")
        endif()
        add_subdirectory(src/gpu)
        # Machine facts use the renderer's backend headers and provider build flags.
        if(NOT LARECOMP_PUBLIC_ARCHIVE_ONLY AND NOT LARECOMP_PUBLIC_ARCHIVE)
            target_sources(larecomp_gpu PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/machine_facts/gpu_facts.cpp")
        endif()
        # The renderer's objects, and plume's archive without plume's include
        # directories in larecomp's own translation units (CMP0131 is NEW with
        # cmake_minimum_required 3.25). The rest of larecomp sees only gpu.h.
        if(LARECOMP_PUBLIC_ARCHIVE)
            target_link_libraries(larecomp PRIVATE larecomp_gpu
                "$<LINK_LIBRARY:WHOLE_ARCHIVE,${LARECOMP_PUBLIC_ARCHIVE}>")
        else()
            target_link_libraries(larecomp PRIVATE larecomp_gpu $<LINK_ONLY:plume>)
        endif()
        target_compile_definitions(larecomp PRIVATE LARECOMP_HAS_GPU=1)
        # larecomp_app.cpp hands the renderer the SDK's window (gpu/native_window.h, which names plume's types): that one
        # file sees plume's headers.
        set_source_files_properties(src/larecomp_app.cpp PROPERTIES
            INCLUDE_DIRECTORIES "$<TARGET_PROPERTY:plume,INTERFACE_INCLUDE_DIRECTORIES>")
        message(STATUS "larecomp: Plume renderer (src/gpu) built for ${LARECOMP_GPU_BACKENDS}")
    endif()

    # The shader pack builder (src/shaderpack): builds the packs the renderer reads from the
    # player's own game files. The shader translator is LAR-XenosRecomp, thirdparty/LAR-XenosRecomp
    # or the checkout LARECOMP_XENOSRECOMP_DIR names. tools/shaderpack_tool is its command line,
    # built on request:  cmake --build <dir> --target larecomp_shaderpack_tool
    add_subdirectory(src/shaderpack)
    add_subdirectory(tools/shaderpack_tool EXCLUDE_FROM_ALL)
    # With --archive this test opens the game's own archive, which takes the key out of the default.xex beside it.
    target_sources(larecomp_test_drive_test PRIVATE src/mc_engine/modloader/archive_key.cpp)
    target_link_libraries(larecomp_test_drive_test PRIVATE larecomp_shaderpack)
    if(NOT LARECOMP_PUBLIC_ARCHIVE)
        target_link_libraries(larecomp PRIVATE larecomp_shaderpack)
    endif()

    # Writing a cache, pack or list file that parallel processes share (src/os/file_replace.h): the pipeline caches and their stamp (src/gpu, src/native_gfx), the mod
    # loader's template cache and, through larecomp_shaderpack and larecomp_citypack below, their files. cmake/LarecompFileReplace.cmake makes the target once.
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/LarecompFileReplace.cmake")
    if(NOT LARECOMP_PUBLIC_ARCHIVE)
        target_link_libraries(larecomp PRIVATE larecomp_file_replace)
    endif()

    # The city pack (src/citypack): the city's geometry for ray tracing, built from the player's own game files and read by the
    # renderer's streamer. tools/citypack_tool is its command line, built on request:  cmake --build <dir> --target larecomp_citypack_tool
    add_subdirectory(src/citypack)
    add_subdirectory(tools/citypack_tool EXCLUDE_FROM_ALL)
    if(NOT LARECOMP_PUBLIC_ARCHIVE)
        target_link_libraries(larecomp PRIVATE larecomp_citypack)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp PRIVATE Threads::Threads)
    endif()

    # MF machine facts
    if(NOT "${LARECOMP_MIN_LAUNCHER}" STREQUAL "")
        set_property(SOURCE src/machine_facts/machine_facts.cpp APPEND PROPERTY
            COMPILE_DEFINITIONS "LARECOMP_MIN_LAUNCHER=\"${LARECOMP_MIN_LAUNCHER}\"")
    endif()

    add_executable(larecomp_machine_facts_test EXCLUDE_FROM_ALL
        src/machine_facts/document_test.cpp src/machine_facts/document.cpp
        src/mc_engine/online/server_browser/browser_query.cpp
        src/mc_engine/online/relay_info.cpp
        src/mc_engine/online/rate_my_ride/rmr_net.cpp
        src/mc_engine/online/rate_my_ride/rmr_protocol.cpp)
    target_include_directories(larecomp_machine_facts_test PRIVATE src)
    target_compile_features(larecomp_machine_facts_test PRIVATE cxx_std_23)
    target_link_libraries(larecomp_machine_facts_test PRIVATE larecomp_citypack)
    if(Threads_FOUND)
        target_link_libraries(larecomp_machine_facts_test PRIVATE Threads::Threads)
    endif()
    if(WIN32)
        target_link_libraries(larecomp_machine_facts_test PRIVATE ws2_32)
    endif()

    # rexglue 0.7.4
    if(WIN32)
        # The native_gfx diagnostics use std::fopen on purpose (append-only text
        # logs, no error path worth the fopen_s dance). MSVC's CRT marks it
        # deprecated; the _s variants are not portable, so opt out project-wide.
        target_compile_definitions(larecomp PRIVATE _CRT_SECURE_NO_WARNINGS)

        target_link_libraries(larecomp
            PRIVATE
            # (the native_gfx guest-visible object allocator, guest/host_heap.cpp, needs o1heap: see below)
            dxgi
            # native_gfx D3D12 backend (D3D12SerializeRootSignature etc.)
            d3d12
            # native_gfx memory census (GetProcessMemoryInfo)
            psapi
            # real-world weather fetch (mc_engine/gameplay/real_weather.cpp)
            winhttp
            # audio mixer thread priority (mc_engine/hooks/audio_mixer.cpp): MMCSS
            avrt
            # custom MP3 radio (mc_engine/mp3custom): Media Foundation decode.
            # XAudio2 itself is loaded by name at runtime, so it needs no lib.
            mfplat
            mfreadwrite
            mfuuid
            ole32
            # Rate My Ride client sockets (mc_engine/online/rate_my_ride)
            ws2_32
            # timeBeginPeriod/timeEndPeriod (the frame timing); rexglue 0.10 linked winmm publicly, 0.11 does not
            winmm
        )
        if(MINGW)
            # What the sources ask for with #pragma comment(lib, ...) (crash_handler.cpp,
            # guest_profiler.cpp, adaptive_triggers.cpp, device_watch.cpp, identity_core.cpp, identity_ui.cpp),
            # which Clang for MinGW does not turn into a link request, and what MSVC's
            # default libraries cover (the ones llvm-mingw's driver does not: winmm for
            # timeBeginPeriod, dxguid for the DirectInput GUID_* of the wheel code, ntdll).
            # advapi32, shell32, user32 and kernel32 are the driver's own defaults.
            target_link_libraries(larecomp
                PRIVATE
                dbghelp
                setupapi
                cfgmgr32
                hid
                shlwapi
                crypt32
                comdlg32
                winmm
                dxguid
                ntdll
                uuid
            )
            # The names of larecomp.exe's own functions, for the crash report and the thread report (src/crash_symtab.h). dbghelp reads PDB
            # files, not the DWARF this build has, and a PDB lld writes holds only the symbols that are visible outside their object file:
            # ThinLTO makes about a third of the functions internal, and for those dbghelp would answer with the nearest public symbol before
            # them, a wrong name. So the program below reads the executable's own symbol table, right after the link and before the strip
            # that follows, and writes larecomp.exe.sym beside it, with every function in it (the translated code's too, rex_sub_82XXXXXX).
            # The game reads the file when a report is written; without it a frame shows its offset, as before.
            if(NOT LARECOMP_PUBLIC_ARCHIVE_ONLY)
                add_executable(larecomp_symtab_tool src/crash_symtab_tool.cpp)
                target_include_directories(larecomp_symtab_tool PRIVATE src)
                # Runs on the build machine in the middle of the build, before the C++ runtime DLLs are beside anything.
                target_link_options(larecomp_symtab_tool PRIVATE -static)
                add_dependencies(larecomp larecomp_symtab_tool)
                larecomp_stage(larecomp "$<TARGET_FILE_NAME:larecomp>.sym" other OPTIONAL)
                add_custom_command(TARGET larecomp POST_BUILD
                    COMMAND larecomp_symtab_tool "$<TARGET_FILE:larecomp>" "$<TARGET_FILE:larecomp>.sym"
                    COMMENT "Writing the names of larecomp.exe's functions (larecomp.exe.sym)"
                    VERBATIM)
            endif()
            # What the strip below takes out of the executable is split into
            # larecomp.exe.debug beside it, as the MCLA fork does for mcla.exe. In a player
            # build (ThinLTO) that is 6.7 MB, 6.6 MB of it the COFF symbol table (the names
            # larecomp.exe.sym above is made from) and 173 KB DWARF, 15 KB of that line
            # tables: llvm-symbolizer can name an address from it, not give a file and line.
            # Nothing reads it at run time.
            get_filename_component(_larecomp_compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
            find_program(LARECOMP_OBJCOPY NAMES llvm-objcopy objcopy HINTS "${_larecomp_compiler_dir}")
            if(LARECOMP_OBJCOPY AND NOT LARECOMP_PUBLIC_ARCHIVE_ONLY)
                larecomp_stage(larecomp "$<TARGET_FILE_NAME:larecomp>.debug" other OPTIONAL)
                add_custom_command(TARGET larecomp POST_BUILD
                    COMMAND "${CMAKE_COMMAND}" "-DOBJCOPY=${LARECOMP_OBJCOPY}" "-DEXE=$<TARGET_FILE:larecomp>"
                            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/SplitDebugInfo.cmake"
                    COMMENT "Splitting the debug information off larecomp.exe"
                    VERBATIM)
            elseif(NOT LARECOMP_PUBLIC_ARCHIVE_ONLY)
                message(WARNING "llvm-objcopy was not found: larecomp.exe keeps its debug information")
            endif()
        endif()
    endif()

    # The frame maths of the ASPECT RATIO setting (src/mc_engine/display/frame_fit.h) has a check that needs no game:
    # cmake --build <dir> --target larecomp_frame_fit_test, then run it (exit 0 = passed).
    add_executable(larecomp_frame_fit_test EXCLUDE_FROM_ALL src/mc_engine/display/frame_fit_test.cpp)
    # The shape of a photo taken in a window that is not 16:9 (src/mc_engine/display/picture_shape.h) has a check that needs no game:
    # cmake --build <dir> --target larecomp_picture_shape_test, then run it (exit 0 = passed).
    add_executable(larecomp_picture_shape_test EXCLUDE_FROM_ALL src/mc_engine/display/picture_shape_test.cpp)
    # The game's screen stays 1280x720 at every window size (src/settings/game_screen.h):
    # cmake --build <dir> --target larecomp_game_screen_test, then run it (exit 0 = passed).
    add_executable(larecomp_game_screen_test EXCLUDE_FROM_ALL src/settings/game_screen_test.cpp)
    # The FULLSCREEN RESOLUTION list's rules (mc_engine/display/display_sizes.h) have a check that needs no
    # display, no SDK and no GPU: cmake --build <dir> --target larecomp_display_sizes_test, then run
    # larecomp_display_sizes_test (exit 0 = passed).
    add_executable(larecomp_display_sizes_test EXCLUDE_FROM_ALL src/mc_engine/display/display_sizes_test.cpp)

    # The shared Rate My Ride server players reach on TCP 31002. Standalone: the
    # store and protocol sources only, no SDK.
    add_executable(larecomp_rmr_server
        src/mc_engine/online/rate_my_ride/rmr_server_main.cpp
        src/mc_engine/online/rate_my_ride/rmr_protocol.cpp
        src/mc_engine/online/rate_my_ride/rmr_store.cpp
        src/mc_engine/online/tournament_schedule.cpp
        src/mc_engine/online/tournament_awards.cpp
        src/mc_engine/online/rate_my_ride/rmr_net.cpp
        src/mc_engine/online/leaderboards/lb_protocol.cpp
        src/mc_engine/online/leaderboards/lb_store.cpp
        src/mc_engine/online/server_abuse/server_abuse.cpp
        thirdparty/monocypher/monocypher.c
    )
    larecomp_enable_sqlite_store(larecomp_rmr_server)
    if(WIN32)
        target_compile_definitions(larecomp_rmr_server PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(larecomp_rmr_server PRIVATE ws2_32)
    endif()
    # The weekly tournament's prize settling (tournament_awards.cpp) and the slot-to-view rule (StatsViewForSlot) have a check that
    # needs no game, no SDK and no network: the real Awards class on the real leaderboard store in a temporary folder.
    # cmake --build <dir> --target larecomp_tournament_awards_test, then run it (exit 0 = passed).
    add_executable(larecomp_tournament_awards_test EXCLUDE_FROM_ALL
        src/mc_engine/online/tournament_awards_test.cpp
        src/mc_engine/online/tournament_schedule.cpp
        src/mc_engine/online/tournament_awards.cpp
        src/mc_engine/online/rate_my_ride/rmr_protocol.cpp
        src/mc_engine/online/leaderboards/lb_protocol.cpp
        src/mc_engine/online/leaderboards/lb_store.cpp
    )
    if(WIN32)
        target_compile_definitions(larecomp_tournament_awards_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()

    add_executable(larecomp_lb_store_limits_test EXCLUDE_FROM_ALL
        src/mc_engine/online/leaderboards/lb_store_limits_test.cpp
        src/mc_engine/online/leaderboards/lb_store.cpp
        src/mc_engine/online/leaderboards/lb_protocol.cpp
        src/mc_engine/online/rate_my_ride/rmr_protocol.cpp
    )
    if(WIN32)
        target_compile_definitions(larecomp_lb_store_limits_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()

    add_executable(larecomp_server_store_durability_test EXCLUDE_FROM_ALL
        src/mc_engine/online/server_store_durability_test.cpp
        src/mc_engine/online/rate_my_ride/rmr_store.cpp
        src/mc_engine/online/rate_my_ride/rmr_protocol.cpp
        src/mc_engine/online/leaderboards/lb_store.cpp
        src/mc_engine/online/leaderboards/lb_protocol.cpp
        src/mc_engine/online/tournament_schedule.cpp
        src/mc_engine/online/tournament_awards.cpp
        thirdparty/monocypher/monocypher.c
    )
    larecomp_enable_sqlite_store(larecomp_server_store_durability_test)
    target_compile_definitions(larecomp_server_store_durability_test PRIVATE LARECOMP_SQLITE_TEST=1)
    if(WIN32)
        target_compile_definitions(larecomp_server_store_durability_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()

    add_executable(larecomp_server_abuse_store_test EXCLUDE_FROM_ALL
        src/mc_engine/online/server_abuse_store_test.cpp
        src/mc_engine/online/rate_my_ride/rmr_store.cpp
        src/mc_engine/online/rate_my_ride/rmr_protocol.cpp
        src/mc_engine/online/leaderboards/lb_store.cpp
        src/mc_engine/online/leaderboards/lb_protocol.cpp
        src/mc_engine/online/tournament_schedule.cpp
        src/mc_engine/online/tournament_awards.cpp
        src/mc_engine/online/server_abuse/server_abuse.cpp
        thirdparty/monocypher/monocypher.c
    )
    larecomp_enable_sqlite_store(larecomp_server_abuse_store_test)
    target_compile_definitions(larecomp_server_abuse_store_test PRIVATE LARECOMP_SQLITE_TEST=1)
    if(WIN32)
        target_compile_definitions(larecomp_server_abuse_store_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(larecomp_server_abuse_store_test PRIVATE ws2_32)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_server_abuse_store_test PRIVATE Threads::Threads)
    endif()

    add_executable(larecomp_server_abuse_core_test EXCLUDE_FROM_ALL
        src/mc_engine/online/server_abuse/server_abuse_core_test.cpp
        src/mc_engine/online/server_abuse/server_abuse.cpp
    )
    target_compile_definitions(larecomp_server_abuse_core_test PRIVATE LARECOMP_SQLITE_TEST=1)
    if(WIN32)
        target_compile_definitions(larecomp_server_abuse_core_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(larecomp_server_abuse_core_test PRIVATE ws2_32)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_server_abuse_core_test PRIVATE Threads::Threads)
    endif()

    add_executable(larecomp_sqlite_store_test EXCLUDE_FROM_ALL
        src/mc_engine/online/sqlite_store_test.cpp
    )
    larecomp_enable_sqlite_store(larecomp_sqlite_store_test)
    target_compile_definitions(larecomp_sqlite_store_test PRIVATE LARECOMP_SQLITE_TEST=1)
    if(WIN32)
        target_compile_definitions(larecomp_sqlite_store_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(larecomp_sqlite_store_test PRIVATE ws2_32)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_sqlite_store_test PRIVATE Threads::Threads)
    endif()

    add_executable(larecomp_rmr_store_local_test EXCLUDE_FROM_ALL
        src/mc_engine/online/rate_my_ride/rmr_store_local_test.cpp
        src/mc_engine/online/rate_my_ride/rmr_store.cpp
        src/mc_engine/online/rate_my_ride/rmr_protocol.cpp
        src/mc_engine/online/leaderboards/lb_store.cpp
        src/mc_engine/online/leaderboards/lb_protocol.cpp
        src/mc_engine/online/tournament_schedule.cpp
        src/mc_engine/online/tournament_awards.cpp
    )
    if(WIN32)
        target_compile_definitions(larecomp_rmr_store_local_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()

    add_executable(larecomp_durable_file_test EXCLUDE_FROM_ALL
        src/mc_engine/online/durable_file_test.cpp
    )
    if(WIN32)
        target_compile_definitions(larecomp_durable_file_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()

    add_executable(larecomp_rmr_log_test EXCLUDE_FROM_ALL
        src/mc_engine/online/rate_my_ride/rmr_log_test.cpp
        src/mc_engine/online/rate_my_ride/rmr_net.cpp
        src/mc_engine/online/rate_my_ride/rmr_protocol.cpp
        src/mc_engine/online/rate_my_ride/rmr_store.cpp
        src/mc_engine/online/leaderboards/lb_store.cpp
        src/mc_engine/online/leaderboards/lb_protocol.cpp
        src/mc_engine/online/tournament_schedule.cpp
        src/mc_engine/online/tournament_awards.cpp
        src/mc_engine/online/server_abuse/server_abuse.cpp
        thirdparty/monocypher/monocypher.c
    )
    larecomp_enable_sqlite_store(larecomp_rmr_log_test)
    if(WIN32)
        target_link_libraries(larecomp_rmr_log_test PRIVATE ws2_32)
        target_compile_definitions(larecomp_rmr_log_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_rmr_log_test PRIVATE Threads::Threads)
    endif()

    add_executable(larecomp_http_server_test EXCLUDE_FROM_ALL
        src/mc_engine/online/http_server_test.cpp
        src/mc_engine/online/rate_my_ride/rmr_net.cpp
        src/mc_engine/online/rate_my_ride/rmr_protocol.cpp
    )
    if(WIN32)
        target_link_libraries(larecomp_http_server_test PRIVATE ws2_32)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_http_server_test PRIVATE Threads::Threads)
    endif()

    add_executable(larecomp_relay_http_test EXCLUDE_FROM_ALL
        src/mc_engine/online/relay_server/relay_http_test.cpp
        thirdparty/monocypher/monocypher.c
    )
    add_executable(larecomp_relay_version_test EXCLUDE_FROM_ALL
        src/mc_engine/online/relay_server/relay_version_test.cpp
        thirdparty/monocypher/monocypher.c
    )
    if(WIN32)
        target_link_libraries(larecomp_relay_version_test PRIVATE ws2_32)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_relay_version_test PRIVATE Threads::Threads)
    endif()
    if(WIN32)
        target_link_libraries(larecomp_relay_http_test PRIVATE ws2_32)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_relay_http_test PRIVATE Threads::Threads)
    endif()

    add_executable(larecomp_relay_privacy_test EXCLUDE_FROM_ALL
        src/mc_engine/online/relay_server/relay_privacy_test.cpp
    )
    if(WIN32)
        target_link_libraries(larecomp_relay_privacy_test PRIVATE ws2_32)
    endif()

    add_executable(larecomp_relay_state_test EXCLUDE_FROM_ALL
        src/mc_engine/online/relay_server/relay_state_test.cpp
        thirdparty/monocypher/monocypher.c
    )
    if(WIN32)
        target_link_libraries(larecomp_relay_state_test PRIVATE ws2_32)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_relay_state_test PRIVATE Threads::Threads)
    endif()

    add_executable(larecomp_relay_service_test EXCLUDE_FROM_ALL
        src/mc_engine/online/relay_server/relay_service_test.cpp
        thirdparty/monocypher/monocypher.c
    )
    target_compile_definitions(larecomp_relay_service_test PRIVATE
        LARECOMP_SERVER_VERSION="relay-test"
        LARECOMP_RELAY_TESTING
        LARECOMP_RELAY_INDEX_CHECKS)
    if(WIN32)
        target_link_libraries(larecomp_relay_service_test PRIVATE ws2_32)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_relay_service_test PRIVATE Threads::Threads)
    endif()

    add_executable(larecomp_relay_vote_test EXCLUDE_FROM_ALL
        src/mc_engine/online/relay_server/relay_vote_test.cpp
        thirdparty/monocypher/monocypher.c
    )
    target_compile_definitions(larecomp_relay_vote_test PRIVATE LARECOMP_RELAY_TESTING)
    if(WIN32)
        target_link_libraries(larecomp_relay_vote_test PRIVATE ws2_32)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_relay_vote_test PRIVATE Threads::Threads)
    endif()

    add_executable(larecomp_relay_limits_test EXCLUDE_FROM_ALL
        src/mc_engine/online/relay_server/relay_limits_test.cpp
        thirdparty/monocypher/monocypher.c
    )
    target_compile_definitions(larecomp_relay_limits_test PRIVATE
        LARECOMP_SERVER_VERSION="relay-test"
        LARECOMP_RELAY_TESTING
        LARECOMP_RELAY_INDEX_CHECKS)
    if(WIN32)
        target_link_libraries(larecomp_relay_limits_test PRIVATE ws2_32)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_relay_limits_test PRIVATE Threads::Threads)
    endif()

    add_executable(larecomp_relay_handover_test EXCLUDE_FROM_ALL
        src/mc_engine/online/relay_server/relay_handover_test.cpp
        thirdparty/monocypher/monocypher.c
    )
    if(WIN32)
        target_link_libraries(larecomp_relay_handover_test PRIVATE ws2_32)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_relay_handover_test PRIVATE Threads::Threads)
    endif()

    add_dependencies(larecomp_relay_handover_test larecomp_relay_server)

    # Friends across two linked relays (relay_link.h): runs two relay processes on loopback.
    add_executable(larecomp_relay_link_test EXCLUDE_FROM_ALL
        src/mc_engine/online/relay_server/relay_link_test.cpp
        thirdparty/monocypher/monocypher.c
    )
    if(WIN32)
        target_link_libraries(larecomp_relay_link_test PRIVATE ws2_32)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_relay_link_test PRIVATE Threads::Threads)
    endif()
    add_dependencies(larecomp_relay_link_test larecomp_relay_server)
    # The same source, for the relay that runs without its other half.
    add_executable(larecomp_relay_link_alone_test EXCLUDE_FROM_ALL
        src/mc_engine/online/relay_server/relay_link_test.cpp
        thirdparty/monocypher/monocypher.c
    )
    target_compile_definitions(larecomp_relay_link_alone_test PRIVATE LARECOMP_RELAY_LINK_ALONE)
    if(WIN32)
        target_link_libraries(larecomp_relay_link_alone_test PRIVATE ws2_32)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_relay_link_alone_test PRIVATE Threads::Threads)
    endif()
    add_dependencies(larecomp_relay_link_alone_test larecomp_relay_server)
    # Load tool for the relay capacity runs: never shipped, built with only
    # the wire protocol header and Linux sockets. It and its loopback relay
    # check are Linux-only (WSL and the VPS); the pure logic check is portable.
    add_executable(larecomp_relay_load_core_test EXCLUDE_FROM_ALL
        src/mc_engine/online/relay_server/relay_load_core_test.cpp
        src/mc_engine/online/relay_server/relay_load_core.h
    )
    if(Threads_FOUND)
        target_link_libraries(larecomp_relay_load_core_test PRIVATE Threads::Threads)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(larecomp_relay_load_tool EXCLUDE_FROM_ALL
            src/mc_engine/online/relay_server/relay_load_tool.cpp
            src/mc_engine/online/relay_server/relay_load_core.h
        )
        add_executable(larecomp_relay_load_relay_test EXCLUDE_FROM_ALL
            src/mc_engine/online/relay_server/relay_load_relay_test.cpp
        )
        if(Threads_FOUND)
            target_link_libraries(larecomp_relay_load_tool PRIVATE Threads::Threads)
            target_link_libraries(larecomp_relay_load_relay_test PRIVATE Threads::Threads)
        endif()
        add_dependencies(larecomp_relay_load_relay_test larecomp_relay_server larecomp_relay_load_tool)
    endif()
    add_executable(larecomp_online_server_compat_test EXCLUDE_FROM_ALL
        src/mc_engine/online/online_server_compat_test.cpp
        src/mc_engine/online/master_server/identity_registry.cpp
        src/mc_engine/online/rate_my_ride/rmr_net.cpp
        src/mc_engine/online/rate_my_ride/rmr_protocol.cpp
        src/mc_engine/online/rate_my_ride/rmr_store.cpp
        src/mc_engine/online/leaderboards/lb_protocol.cpp
        src/mc_engine/online/leaderboards/lb_store.cpp
        src/mc_engine/online/tournament_schedule.cpp
        src/mc_engine/online/tournament_awards.cpp
        thirdparty/monocypher/monocypher.c
    )
    larecomp_enable_sqlite_store(larecomp_online_server_compat_test)
    if(WIN32)
        target_link_libraries(larecomp_online_server_compat_test PRIVATE ws2_32)
        target_compile_definitions(larecomp_online_server_compat_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_online_server_compat_test PRIVATE Threads::Threads)
    endif()

    # The online relay (UDP 31000) anyone can host, and the master server
    # (UDP+TCP 31003) that lists those relays in the in-game server browser.
    # Standalone, no SDK.
    option(LARECOMP_RELAY_LOAD_BUILD
        "Build larecomp_relay_server with the test-only /status counters used by the relay load tool" OFF)
    add_executable(larecomp_relay_server
        src/mc_engine/online/relay_server/relay_server.cpp
        src/mc_engine/online/server_abuse/server_abuse.cpp
        thirdparty/monocypher/monocypher.c
    )
    if(LARECOMP_RELAY_LOAD_BUILD)
        target_compile_definitions(larecomp_relay_server PRIVATE LARECOMP_RELAY_TESTING)
    endif()
    add_executable(larecomp_master_server
        src/mc_engine/online/master_server/master_server_main.cpp
        src/mc_engine/online/master_server/identity_registry.cpp
        src/mc_engine/online/rate_my_ride/rmr_net.cpp
        src/mc_engine/online/rate_my_ride/rmr_protocol.cpp
        src/mc_engine/online/server_abuse/server_abuse.cpp
        thirdparty/monocypher/monocypher.c
    )
    larecomp_enable_sqlite_store(larecomp_master_server)
    # Host test of the master server contract: --data-dir, /status, SIGTERM
    # and systemd socket activation on loopback only.
    add_executable(larecomp_master_server_test EXCLUDE_FROM_ALL
        src/mc_engine/online/master_server/master_server_test.cpp
        src/mc_engine/online/master_server/identity_registry.cpp
        src/mc_engine/online/rate_my_ride/rmr_net.cpp
        src/mc_engine/online/rate_my_ride/rmr_protocol.cpp
        thirdparty/monocypher/monocypher.c
    )
    larecomp_enable_sqlite_store(larecomp_master_server_test)
    if(WIN32)
        target_compile_definitions(larecomp_master_server_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(larecomp_master_server_test PRIVATE ws2_32)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_master_server_test PRIVATE Threads::Threads)
    endif()
    # Host test of the master admin panel (--admin-port): off by default, loopback only,
    # its own key, Host and Origin checks, hiding a relay across a restart, read-only
    # nick lookup. Loopback ports 31600-31699 only.
    add_executable(larecomp_master_admin_test EXCLUDE_FROM_ALL
        src/mc_engine/online/master_server/master_admin_test.cpp
        src/mc_engine/online/master_server/identity_registry.cpp
        src/mc_engine/online/rate_my_ride/rmr_net.cpp
        src/mc_engine/online/rate_my_ride/rmr_protocol.cpp
        thirdparty/monocypher/monocypher.c
    )
    larecomp_enable_sqlite_store(larecomp_master_admin_test)
    if(WIN32)
        target_compile_definitions(larecomp_master_admin_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(larecomp_master_admin_test PRIVATE ws2_32)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_master_admin_test PRIVATE Threads::Threads)
    endif()
    # Host test of the Rate My Ride server contract: --data-dir, /status,
    # SIGTERM and systemd socket activation on loopback only.
    add_executable(larecomp_rmr_server_test EXCLUDE_FROM_ALL
        src/mc_engine/online/rate_my_ride/rmr_server_test.cpp
        src/mc_engine/online/rate_my_ride/rmr_protocol.cpp
        src/mc_engine/online/rate_my_ride/rmr_store.cpp
        src/mc_engine/online/tournament_schedule.cpp
        src/mc_engine/online/tournament_awards.cpp
        src/mc_engine/online/rate_my_ride/rmr_net.cpp
        src/mc_engine/online/leaderboards/lb_protocol.cpp
        src/mc_engine/online/leaderboards/lb_store.cpp
        src/mc_engine/online/server_abuse/server_abuse.cpp
        thirdparty/monocypher/monocypher.c
    )
    larecomp_enable_sqlite_store(larecomp_rmr_server_test)
    target_compile_definitions(larecomp_rmr_server_test PRIVATE LARECOMP_SQLITE_TEST=1)
    if(WIN32)
        target_compile_definitions(larecomp_rmr_server_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(larecomp_rmr_server_test PRIVATE ws2_32)
    elseif(Threads_FOUND)
        target_link_libraries(larecomp_rmr_server_test PRIVATE Threads::Threads)
    endif()
    add_executable(larecomp_identity_registry_limits_test EXCLUDE_FROM_ALL
        src/mc_engine/online/master_server/identity_registry_limits_test.cpp
        src/mc_engine/online/master_server/identity_registry.cpp
        thirdparty/monocypher/monocypher.c
    )
    larecomp_enable_sqlite_store(larecomp_identity_registry_limits_test)
    target_compile_definitions(larecomp_identity_registry_limits_test PRIVATE LARECOMP_SQLITE_TEST=1)
    add_executable(larecomp_identity_registry_startup_test EXCLUDE_FROM_ALL
        src/mc_engine/online/master_server/identity_registry_startup_test.cpp
        src/mc_engine/online/master_server/identity_registry.cpp
        thirdparty/monocypher/monocypher.c
    )
    larecomp_enable_sqlite_store(larecomp_identity_registry_startup_test)
    target_compile_definitions(larecomp_identity_registry_startup_test PRIVATE LARECOMP_SQLITE_TEST=1)
    if(WIN32)
        target_compile_definitions(larecomp_identity_registry_startup_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(larecomp_identity_registry_startup_test PRIVATE ws2_32)
    endif()
    if(WIN32)
        target_compile_definitions(larecomp_identity_registry_limits_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(larecomp_identity_registry_limits_test PRIVATE ws2_32)
    endif()
    if(WIN32)
        target_link_libraries(larecomp_relay_server PRIVATE ws2_32)
        target_compile_definitions(larecomp_master_server PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(larecomp_master_server PRIVATE ws2_32)
    endif()
    set(LARECOMP_SERVER_VERSION "unknown" CACHE STRING
        "Version string compiled into the standalone servers (for example the git commit)")
    set(LARECOMP_TEST_SERVER_VERSION "${LARECOMP_SERVER_VERSION}" CACHE STRING
        "Version string the server host tests expect in /status")
    foreach(_larecomp_server larecomp_relay_server larecomp_master_server larecomp_rmr_server)
        target_compile_definitions(${_larecomp_server} PRIVATE
            LARECOMP_SERVER_VERSION="${LARECOMP_SERVER_VERSION}")
    endforeach()
    foreach(_larecomp_server_test larecomp_master_server_test larecomp_rmr_server_test)
        target_compile_definitions(${_larecomp_server_test} PRIVATE
            LARECOMP_SERVER_VERSION="${LARECOMP_SERVER_VERSION}"
            LARECOMP_TEST_SERVER_VERSION="${LARECOMP_TEST_SERVER_VERSION}")
    endforeach()
    target_compile_definitions(larecomp_master_admin_test PRIVATE
        LARECOMP_SERVER_VERSION="${LARECOMP_SERVER_VERSION}")
    # The --bind <ip> option of the three servers above (src/mc_engine/online/bind_address.h; also LARECOMP_BIND) has a check
    # that needs no game, no SDK and no real server, on loopback only (127.0.0.1 and 127.0.0.2; it never opens a socket on
    # every interface): cmake --build <dir> --target larecomp_bind_address_test, then run it (exit 0 = passed).
    # src/mc_engine/online/server_bind_check.ps1 checks the real servers (what they listen on, the trio on loopback).
    add_executable(larecomp_bind_address_test EXCLUDE_FROM_ALL
        src/mc_engine/online/bind_address_test.cpp
        src/mc_engine/online/rate_my_ride/rmr_net.cpp
        src/mc_engine/online/rate_my_ride/rmr_protocol.cpp
    )
    if(WIN32)
        target_compile_definitions(larecomp_bind_address_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_link_libraries(larecomp_bind_address_test PRIVATE ws2_32)
    endif()
    if(Threads_FOUND)
        target_link_libraries(larecomp_bind_address_test PRIVATE Threads::Threads)
    endif()

    # larecomp_online_tool: the launcher's command-line view of the online side (the server list with each relay's
    # details and rooms and its icon; one JSON document on stdout, see src/mc_engine/online/online_tool/README.md).
    # Built from the game's own protocol and browser code (server_browser/browser_query.cpp, relay_info.cpp), so the
    # game and the launcher read an answer the same way. Standalone like the servers above: no SDK.
    # The identity commands (online_tool/identity_commands.cpp, README-identity.md) use the game's identity files code:
    # the key file, its seal, the ticket cache and the backup (identity/identity_core.cpp), the relay and master exchange
    # (identity/identity_net.cpp), the gamertag rules (identity/identity_rename.cpp) and the save profile store.
    # The rmr, lb and tournament commands (online_tool_remote.cpp) read the Rate My Ride + leaderboards server with the game's
    # own codecs (rmr_protocol, lb_protocol, tournament_schedule) and HTTP client (rmr_net); with --profile they take the
    # player's Rate My Ride token from the same key file (identity_core).
    set(LARECOMP_ONLINE_TOOL_SOURCES
        src/mc_engine/online/online_tool/online_tool.cpp
        src/mc_engine/online/online_tool/online_tool_remote.cpp
        src/mc_engine/online/online_tool/identity_commands.cpp
        src/mc_engine/online/online_tool/game_guard.cpp
        src/mc_engine/online/online_tool/profile_ref.cpp
        src/mc_engine/online/server_browser/browser_query.cpp
        src/mc_engine/online/relay_info.cpp
        src/mc_engine/online/rate_my_ride/rmr_net.cpp
        src/mc_engine/online/rate_my_ride/rmr_protocol.cpp
        src/mc_engine/online/leaderboards/lb_protocol.cpp
        src/mc_engine/online/tournament_schedule.cpp
        src/mc_engine/online/identity/identity_core.cpp
        src/mc_engine/online/identity/identity_net.cpp
        src/mc_engine/online/identity/identity_rename.cpp
        src/profile/larecomp_profile_store.cpp
        thirdparty/monocypher/monocypher.c
    )
    add_executable(larecomp_online_tool
        src/mc_engine/online/online_tool/online_tool_main.cpp
        ${LARECOMP_ONLINE_TOOL_SOURCES}
    )
    target_include_directories(larecomp_online_tool PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    if(WIN32)
        # shell32: CommandLineToArgvW, so a folder with an accent in its name reaches the tool as UTF-8. crypt32: the DPAPI
        # seal of the key file (a pragma does the same for MSVC and clang-cl, not for MinGW).
        target_link_libraries(larecomp_online_tool PRIVATE ws2_32 shell32 crypt32)
        target_compile_definitions(larecomp_online_tool PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    if(Threads_FOUND)
        target_link_libraries(larecomp_online_tool PRIVATE Threads::Threads)
    endif()
    # The tool's check needs no game and talks only to fake relays and a fake master on 127.0.0.1 (plus answers recorded
    # once from a real relay): golden sizes of every message, the recorded answers, hostile text, the list's states,
    # icons and the JSON documents. cmake --build <build dir> --target larecomp_online_tool_test, then run it
    # (exit 0 = passed).
    add_executable(larecomp_online_tool_test EXCLUDE_FROM_ALL
        src/mc_engine/online/online_tool/online_tool_test.cpp
        ${LARECOMP_ONLINE_TOOL_SOURCES}
    )
    target_include_directories(larecomp_online_tool_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    if(WIN32)
        target_link_libraries(larecomp_online_tool_test PRIVATE ws2_32 crypt32)
        target_compile_definitions(larecomp_online_tool_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    if(Threads_FOUND)
        target_link_libraries(larecomp_online_tool_test PRIVATE Threads::Threads)
    endif()
    # The identity commands' check: the key file and backup formats (with a golden backup made before the identity code
    # was split), the closed-game rule, that no document holds a secret, and every command against the real nick
    # registry (identity/master_server) and a fake relay on 127.0.0.1: claim, taken, recover, cancel, rename, the limits.
    # cmake --build <build dir> --target larecomp_online_tool_identity_test, then run it (exit 0 = passed).
    add_executable(larecomp_online_tool_identity_test EXCLUDE_FROM_ALL
        src/mc_engine/online/online_tool/identity_commands_test.cpp
        src/mc_engine/online/master_server/identity_registry.cpp
        ${LARECOMP_ONLINE_TOOL_SOURCES}
    )
    larecomp_enable_sqlite_store(larecomp_online_tool_identity_test)
    target_compile_definitions(larecomp_online_tool_identity_test PRIVATE LARECOMP_SQLITE_TEST=1)
    target_include_directories(larecomp_online_tool_identity_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    if(WIN32)
        target_link_libraries(larecomp_online_tool_identity_test PRIVATE ws2_32 crypt32)
        target_compile_definitions(larecomp_online_tool_identity_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    if(Threads_FOUND)
        target_link_libraries(larecomp_online_tool_identity_test PRIVATE Threads::Threads)
    endif()
    # The game's own identity files (identity_store.cpp, identity_client.cpp) compiled without the SDK, against stand-ins for
    # the SDK's profile and runtime, the settings and the log (identity/test/stubs), and exercised through their public API:
    # same results and same log lines as before the identity code was split (identity/test/identity_adapter_compare.ps1
    # runs it against the code before and after). cmake --build <build dir> --target larecomp_identity_adapter_test, then
    # run it with one of: fresh existing unreadable legacy legacyxuid ops client wrongclock (exit 0 = passed).
    add_executable(larecomp_identity_adapter_test EXCLUDE_FROM_ALL
        src/mc_engine/online/identity/test/identity_adapter_test.cpp
        src/mc_engine/online/identity/identity_store.cpp
        src/mc_engine/online/identity/identity_client.cpp
        src/mc_engine/online/identity/identity_core.cpp
        src/mc_engine/online/identity/identity_net.cpp
        src/mc_engine/online/relay_info_config.cpp
        src/mc_engine/online/relay_info.cpp
        src/mc_engine/online/rate_my_ride/rmr_net.cpp
        src/mc_engine/online/master_server/identity_registry.cpp
        thirdparty/monocypher/monocypher.c
    )
    larecomp_enable_sqlite_store(larecomp_identity_adapter_test)
    target_compile_definitions(larecomp_identity_adapter_test PRIVATE LARECOMP_SQLITE_TEST=1)
    target_include_directories(larecomp_identity_adapter_test BEFORE PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src/mc_engine/online/identity/test/stubs")
    # the identity sources include settings/immortal.h (no exit-time destructors); the stubs above still win
    target_include_directories(larecomp_identity_adapter_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    if(WIN32)
        target_link_libraries(larecomp_identity_adapter_test PRIVATE ws2_32 crypt32)
        target_compile_definitions(larecomp_identity_adapter_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    if(Threads_FOUND)
        target_link_libraries(larecomp_identity_adapter_test PRIVATE Threads::Threads)
    endif()
    # The request for a website code (identity/site_link.cpp) with a made-up player and master: no game, no SDK.
    #   cmake --build <dir> --target larecomp_site_link_test, then run it (exit 0 = passed).
    add_executable(larecomp_site_link_test EXCLUDE_FROM_ALL
        src/mc_engine/online/identity/test/site_link_test.cpp
        src/mc_engine/online/identity/site_link.cpp
        src/os/curl_get.cpp
        thirdparty/monocypher/monocypher.c
    )
    target_include_directories(larecomp_site_link_test BEFORE PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src/mc_engine/online/identity/test/stubs")
    target_include_directories(larecomp_site_link_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(larecomp_site_link_test PRIVATE cxx_std_23)
    target_link_libraries(larecomp_site_link_test PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    if(WIN32)
        target_link_libraries(larecomp_site_link_test PRIVATE winhttp ws2_32)
        target_compile_definitions(larecomp_site_link_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    # The check of the rmr, lb and tournament commands: answers recorded from the real stores, hostile answers, and a
    # loopback server made of the real larecomp_rmr_server's own store code (rmr_store, lb_store, tournament_awards;
    # no SDK) on 127.0.0.1 only; the token read from a profile's key file; the file the game writes for the stats
    # views (online_tables_core.cpp, the very code the game calls). Needs no game and no real server.
    add_executable(larecomp_online_tool_remote_test EXCLUDE_FROM_ALL
        src/mc_engine/online/online_tool/online_tool_remote_test.cpp
        ${LARECOMP_ONLINE_TOOL_SOURCES}
        src/mc_engine/online/rate_my_ride/rmr_store.cpp
        src/mc_engine/online/leaderboards/lb_store.cpp
        src/mc_engine/online/tournament_awards.cpp
        src/mc_engine/online/online_tables_core.cpp
    )
    larecomp_enable_sqlite_store(larecomp_online_tool_remote_test)
    target_include_directories(larecomp_online_tool_remote_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    if(WIN32)
        target_link_libraries(larecomp_online_tool_remote_test PRIVATE ws2_32 crypt32)
        target_compile_definitions(larecomp_online_tool_remote_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    if(Threads_FOUND)
        target_link_libraries(larecomp_online_tool_remote_test PRIVATE Threads::Threads)
    endif()

    # The value steps and texts of the pause-menu rows the launcher also has (pause_parity_rows.h) have a
    # check that needs no game: cmake --build <dir> --target larecomp_pause_parity_test, then run it
    # (exit 0 = passed).
    add_executable(larecomp_pause_parity_test EXCLUDE_FROM_ALL src/mc_engine/menus/pause_parity_rows_test.cpp)
    add_executable(larecomp_pause_tab_rows_test EXCLUDE_FROM_ALL src/mc_engine/menus/pause_tab_rows_test.cpp)
    add_executable(larecomp_system_link_rows_test EXCLUDE_FROM_ALL src/mc_engine/menus/system_link_rows_test.cpp)
    # The official server's name and number are one server, and its look-up makes nobody wait (server_alias.h).
    add_executable(larecomp_server_alias_test EXCLUDE_FROM_ALL src/mc_engine/online/server_alias_test.cpp
        src/mc_engine/online/rate_my_ride/rmr_net.cpp)
    if(WIN32)
        target_link_libraries(larecomp_server_alias_test PRIVATE ws2_32)
    endif()
    # Server names looked up away from the game's thread (name_cache.h): pure logic, about eight seconds.
    add_executable(larecomp_name_cache_test EXCLUDE_FROM_ALL src/mc_engine/online/name_cache_test.cpp)
    # A switch on and a change of server while a name is slow or wrong (system_link_switch.inc): no network.
    add_executable(larecomp_system_link_switch_test EXCLUDE_FROM_ALL src/mc_engine/online/system_link_switch_test.cpp)
    # Which of the two official servers AUTO and Quick Match pick (server_auto.h): pure logic.
    add_executable(larecomp_server_auto_test EXCLUDE_FROM_ALL src/mc_engine/online/server_auto_test.cpp)
    # AUTO against two made-up servers on this machine (server_auto_control.h).
    add_executable(larecomp_server_auto_control_test EXCLUDE_FROM_ALL
        src/mc_engine/online/server_auto_control_test.cpp src/mc_engine/online/server_auto_control.cpp
        src/mc_engine/online/server_browser/browser_query.cpp src/mc_engine/online/relay_info.cpp
        src/mc_engine/online/rate_my_ride/rmr_net.cpp src/mc_engine/online/rate_my_ride/rmr_protocol.cpp)
    if(WIN32)
        target_link_libraries(larecomp_server_auto_control_test PRIVATE ws2_32)
    endif()
    add_executable(larecomp_online_version_test EXCLUDE_FROM_ALL src/mc_engine/online/online_version_test.cpp)
    # Which tournament replies may still be written into the game, and the server browser's refresh pace and master-list reuse:
    # pure logic, no SDK. cmake --build <build dir> --target <name>, then run it (exit 0 = passed).
    add_executable(larecomp_tournament_reply_gate_test EXCLUDE_FROM_ALL src/mc_engine/online/tournament_reply_gate_test.cpp)
    add_executable(larecomp_browser_refresh_policy_test EXCLUDE_FROM_ALL
        src/mc_engine/online/server_browser/browser_refresh_policy_test.cpp)
    # The net manager's send list (room for 30 remote players, no append past the end) and the priority-send rule of the car sync:
    # pure logic, no SDK. cmake --build <build dir> --target <name>, then run it (exit 0 = passed).
    add_executable(larecomp_net_peer_list_test EXCLUDE_FROM_ALL src/mc_engine/online/net_peer_list_test.cpp)
    # Whether the online tables have a place for one more player.
    add_executable(larecomp_net_places_test EXCLUDE_FROM_ALL src/mc_engine/online/net_places_test.cpp)
    add_executable(larecomp_net_sync_priority_test EXCLUDE_FROM_ALL src/mc_engine/online/net_sync_priority_test.cpp)
    add_executable(larecomp_online_preflight_test EXCLUDE_FROM_ALL
        src/mc_engine/online/online_preflight_test.cpp
        src/mc_engine/online/relay_info.cpp)
    if(WIN32)
        target_link_libraries(larecomp_online_preflight_test PRIVATE ws2_32)
        target_compile_definitions(larecomp_online_preflight_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    if(Threads_FOUND)
        target_link_libraries(larecomp_online_preflight_test PRIVATE Threads::Threads)
    endif()
    # Shared expression vectors, pause-menu rule parity, and native input gates.
    add_executable(larecomp_ui_expr_test EXCLUDE_FROM_ALL src/settings/ui_expr_test.cpp)
    target_include_directories(larecomp_ui_expr_test PRIVATE src)
    target_link_libraries(larecomp_ui_expr_test PRIVATE larecomp_tomlplusplus)
    add_executable(larecomp_ui_parity_test EXCLUDE_FROM_ALL src/settings/ui_parity_test.cpp)
    target_include_directories(larecomp_ui_parity_test PRIVATE src)
    target_link_libraries(larecomp_ui_parity_test PRIVATE larecomp_tomlplusplus)
    add_executable(larecomp_row_dependency_test EXCLUDE_FROM_ALL src/mc_engine/menus/row_dependency_test.cpp)
    target_include_directories(larecomp_row_dependency_test PRIVATE src src/mc_engine)
    # The Discord presence switch (larecomp_discord_rpc, live: src/discord_rpc/rpc_toggle_rules.h) has a check that needs no game and no Discord; it
    # also reads the sources that use the rules, so it takes the src folder: cmake --build <dir> --target larecomp_rpc_toggle_test, then run
    # <dir>/larecomp_rpc_toggle_test <src folder> (exit 0 = passed).
    add_executable(larecomp_rpc_toggle_test EXCLUDE_FROM_ALL src/discord_rpc/rpc_toggle_rules_test.cpp)
    target_include_directories(larecomp_rpc_toggle_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    # The Discord IPC socket writer (src/discord_rpc/rpc_write.h) reports failure instead of raising SIGPIPE
    # when Discord has closed the socket:
    #   cmake --build <dir> --target larecomp_rpc_client_test, then run <dir>/larecomp_rpc_client_test (exit 0 = passed).
    add_executable(larecomp_rpc_client_test EXCLUDE_FROM_ALL src/discord_rpc/rpc_client_test.cpp)
    target_include_directories(larecomp_rpc_client_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    if(WIN32)
        target_link_libraries(larecomp_rpc_client_test PRIVATE ws2_32)
    endif()
    # The thread priority intents (src/os/thread_priority.h) have a check that needs no game:
    #   cmake --build <dir> --target larecomp_thread_priority_test, then run it (exit 0 = passed).
    add_executable(larecomp_thread_priority_test EXCLUDE_FROM_ALL
        src/os/thread_priority_test.cpp
        src/os/thread_priority.cpp
    )
    target_include_directories(larecomp_thread_priority_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(larecomp_thread_priority_test PRIVATE cxx_std_23)
    if(WIN32)
        target_compile_definitions(larecomp_thread_priority_test PRIVATE LARECOMP_THREAD_PRIORITY_TEST)
    endif()
    # std::thread: glibc before 2.34 needs libpthread named at the link.
    find_package(Threads REQUIRED)
    target_link_libraries(larecomp_thread_priority_test PRIVATE Threads::Threads)
    # How a cache, pack or list file that parallel processes share is written (src/os/file_replace.h: a temporary name of its own, one step over the old file, tried again while another
    # process has it open, the same bytes already there count as done; the 2026-11-22 case: two parallel runs built the hit data at once and one failed with "the texture file could
    # not be moved into place"), and the readers' side of the pipeline caches and the Direct3D 12 library file. No game files, no archive, no SDK; the race runs eight threads:
    #   cmake --build <dir> --target larecomp_file_replace_test, then run it [<scratch folder>] (exit 0 = passed).
    add_executable(larecomp_file_replace_test EXCLUDE_FROM_ALL
        src/os/file_replace_test.cpp
        src/os/file_replace.cpp
    )
    target_include_directories(larecomp_file_replace_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(larecomp_file_replace_test PRIVATE cxx_std_23)
    target_link_libraries(larecomp_file_replace_test PRIVATE Threads::Threads)
    if(WIN32)
        target_compile_definitions(larecomp_file_replace_test PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
    endif()
    # The thread QoS decision and its call sequences (src/os/thread_qos.h) have a check that needs no game:
    #   cmake --build <dir> --target larecomp_thread_qos_test, then run it (exit 0 = passed).
    add_executable(larecomp_thread_qos_test EXCLUDE_FROM_ALL
        src/os/thread_qos_test.cpp
        src/os/thread_qos.cpp
    )
    target_include_directories(larecomp_thread_qos_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(larecomp_thread_qos_test PRIVATE cxx_std_23)
    target_link_libraries(larecomp_thread_qos_test PRIVATE Threads::Threads)
    # The AppImage variable rule (src/os/appimage_env.h) has a check that needs no game:
    #   cmake --build <dir> --target larecomp_appimage_env_test, then run it (exit 0 = passed).
    add_executable(larecomp_appimage_env_test EXCLUDE_FROM_ALL
        src/os/appimage_env_test.cpp
        src/os/appimage_env.cpp
    )
    target_include_directories(larecomp_appimage_env_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(larecomp_appimage_env_test PRIVATE cxx_std_23)
    # The writable scratch for the dev options (src/os/dev_scratch.h) has a check that needs no game:
    #   cmake --build <dir> --target larecomp_dev_scratch_test, then run it (exit 0 = passed).
    if(UNIX)
        add_executable(larecomp_dev_scratch_test EXCLUDE_FROM_ALL src/os/dev_scratch_test.cpp)
        target_include_directories(larecomp_dev_scratch_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
        target_compile_features(larecomp_dev_scratch_test PRIVATE cxx_std_23)
    endif()
    # The yield and the sleep (src/os/thread_yield.h) have a check that needs no game:
    #   cmake --build <dir> --target larecomp_thread_yield_test, then run it (exit 0 = passed).
    add_executable(larecomp_thread_yield_test EXCLUDE_FROM_ALL
        src/os/thread_yield_test.cpp
        src/os/thread_yield.cpp
    )
    target_include_directories(larecomp_thread_yield_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(larecomp_thread_yield_test PRIVATE cxx_std_23)
    target_link_libraries(larecomp_thread_yield_test PRIVATE Threads::Threads)
    # The libcurl GET (src/os/curl_get.h) has a check that needs no game and no network (a server on 127.0.0.1 in the test):
    #   cmake --build <dir> --target larecomp_curl_get_test, then run it (exit 0 = passed; it skips itself where there is no libcurl).
    add_executable(larecomp_curl_get_test EXCLUDE_FROM_ALL
        src/os/curl_get_test.cpp
        src/os/curl_get.cpp
    )
    target_include_directories(larecomp_curl_get_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(larecomp_curl_get_test PRIVATE cxx_std_23)
    target_link_libraries(larecomp_curl_get_test PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    # The file chooser answers and the typed path fallback (src/os/file_pick.h) have a check that needs no game, no SDK and no GTK:
    #   cmake --build <dir> --target larecomp_file_pick_test, then run it (exit 0 = passed).
    add_executable(larecomp_file_pick_test EXCLUDE_FROM_ALL
        src/os/file_pick_test.cpp
        src/os/file_pick.cpp
    )
    target_include_directories(larecomp_file_pick_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(larecomp_file_pick_test PRIVATE cxx_std_23)
    # The termination signals (src/os/shutdown_signals.h) have a check that needs no game:
    #   cmake --build <dir> --target larecomp_shutdown_signals_test, then run it (exit 0 = passed).
    add_executable(larecomp_shutdown_signals_test EXCLUDE_FROM_ALL
        src/os/shutdown_signals_test.cpp
        src/os/shutdown_signals.cpp
    )
    target_include_directories(larecomp_shutdown_signals_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(larecomp_shutdown_signals_test PRIVATE cxx_std_23)
    target_link_libraries(larecomp_shutdown_signals_test PRIVATE Threads::Threads)

    # BS-G game runtime staging. Each copy records its output in the manifest.
    # Enumerate source assets rather than staging the build's entire assets/
    # folder, which can also contain the player's codegen inputs.
    if(NOT LARECOMP_PUBLIC_ARCHIVE_ONLY)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/assets")
        file(GLOB_RECURSE _larecomp_assets LIST_DIRECTORIES FALSE CONFIGURE_DEPENDS
            RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/src/assets" "${CMAKE_CURRENT_SOURCE_DIR}/src/assets/*")
        foreach(_larecomp_asset IN LISTS _larecomp_assets)
            larecomp_stage(larecomp "assets/${_larecomp_asset}" data
                SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/src/assets/${_larecomp_asset}")
        endforeach()
    endif()

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/gamecontrollerdb.txt")
        larecomp_stage(larecomp gamecontrollerdb.txt data
            SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/assets/gamecontrollerdb.txt")
        larecomp_stage(larecomp gamecontrollerdb-LICENSE.txt licence LICENCE_FOR gamecontrollerdb.txt
            SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/assets/gamecontrollerdb-LICENSE.txt")
    endif()

    # The starter pipeline list (src/gpu/pipelines.h).
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/mcla_pipelines.bin")
        larecomp_stage(larecomp assets/mcla_pipelines.bin data
            SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/assets/mcla_pipelines.bin")
    endif()

    # The signed FidelityFX runtime for the APIs built here, and its licence.
    if(TARGET larecomp_ffx_vk)
        # The game loads this library at run time, so nothing links it. Its dependency through the
        # static larecomp_gpu only orders compiles under Ninja and does not build the library, so
        # building the larecomp target alone (as the launcher does) needs this to produce it.
        add_dependencies(larecomp larecomp_ffx_vk)
        larecomp_stage(larecomp liblarecomp_ffx_vk.so dll)
        larecomp_stage(larecomp amd_fidelityfx_license.md licence LICENCE_FOR liblarecomp_ffx_vk.so)
    endif()
    if(LARECOMP_FFX_KIT)
        set(_larecomp_ffx_groups core)
        if(LARECOMP_FFX_HAS_FRAMEGENERATION)
            list(APPEND _larecomp_ffx_groups frame_generation)
        endif()
        if(LARECOMP_FFX_HAS_DENOISER AND "D3D12" IN_LIST LARECOMP_GPU_BACKENDS)
            list(APPEND _larecomp_ffx_groups ray_reconstruction)
        endif()
        foreach(_larecomp_group IN LISTS _larecomp_ffx_groups)
            larecomp_kit_group_files("${larecomp_fidelityfx_pins}" "${_larecomp_group}" _larecomp_ffx_files)
            foreach(_larecomp_ffx_file IN LISTS _larecomp_ffx_files)
                if(NOT _larecomp_ffx_file MATCHES "^Kits/FidelityFX/(signedbin/(.*)_(dx12|vk)\\.dll)$")
                    continue()
                endif()
                set(_larecomp_ffx_rel "${CMAKE_MATCH_1}")
                set(_larecomp_ffx_api "${CMAKE_MATCH_3}")
                if((_larecomp_ffx_api STREQUAL "dx12" AND NOT "D3D12" IN_LIST LARECOMP_GPU_BACKENDS) OR
                   (_larecomp_ffx_api STREQUAL "vk" AND NOT "VULKAN" IN_LIST LARECOMP_GPU_BACKENDS))
                    continue()
                endif()
                if(NOT EXISTS "${LARECOMP_FFX_KIT}/${_larecomp_ffx_rel}")
                    message(WARNING "FidelityFX: ${LARECOMP_FFX_KIT}/${_larecomp_ffx_rel} is missing")
                    continue()
                endif()
                cmake_path(GET _larecomp_ffx_rel FILENAME _larecomp_ffx_dll)
                larecomp_stage(larecomp "${_larecomp_ffx_dll}" dll OPTIONAL GROUP "${_larecomp_group}"
                    SOURCE "${LARECOMP_FFX_KIT}/${_larecomp_ffx_rel}")
            endforeach()
        endforeach()
        if(EXISTS "${LARECOMP_FFX_KIT}/docs/license.md")
            larecomp_stage(larecomp amd_fidelityfx_license.md licence OPTIONAL LICENCE_FOR "amd_fidelityfx_*.dll"
                SOURCE "${LARECOMP_FFX_KIT}/docs/license.md")
        endif()
    endif()

    # The signed Streamline runtime for the built groups, including Reflex's
    # Vulkan runtime (NvLowLatencyVk.dll), and the licences from the kit.
    if(LARECOMP_STREAMLINE_KIT)
        set(_larecomp_sl_groups core)
        if(LARECOMP_STREAMLINE_HAS_FRAMEGEN)
            list(APPEND _larecomp_sl_groups frame_generation)
        endif()
        if(LARECOMP_STREAMLINE_HAS_RR)
            list(APPEND _larecomp_sl_groups ray_reconstruction)
        endif()
        foreach(_larecomp_group IN LISTS _larecomp_sl_groups)
            larecomp_kit_group_files("${larecomp_streamline_pins}" "${_larecomp_group}" _larecomp_sl_files)
            foreach(_larecomp_sl_file IN LISTS _larecomp_sl_files)
                if(NOT _larecomp_sl_file MATCHES "^bin/x64/(.*\\.dll)$")
                    continue()
                endif()
                set(_larecomp_sl_dll "${CMAKE_MATCH_1}")
                if(NOT EXISTS "${LARECOMP_STREAMLINE_KIT}/${_larecomp_sl_file}")
                    message(WARNING "Streamline: ${LARECOMP_STREAMLINE_KIT}/${_larecomp_sl_file} is missing")
                    continue()
                endif()
                larecomp_stage(larecomp "${_larecomp_sl_dll}" dll OPTIONAL GROUP "${_larecomp_group}"
                    SOURCE "${LARECOMP_STREAMLINE_KIT}/${_larecomp_sl_file}")
            endforeach()
        endforeach()
        foreach(_larecomp_sl_notice
                "bin/x64/nvngx_dlss.license.txt|nvngx_dlss_license.txt|nvngx_dlss.dll"
                "bin/x64/reflex.license.txt|reflex_license.txt|NvLowLatencyVk.dll"
                "license.txt|streamline_license.txt|sl.interposer.dll"
                "3rd-party-licenses.md|streamline_third_party_licenses.md|sl.interposer.dll")
            string(REPLACE "|" ";" _larecomp_sl_notice "${_larecomp_sl_notice}")
            list(GET _larecomp_sl_notice 0 _larecomp_sl_from)
            list(GET _larecomp_sl_notice 1 _larecomp_sl_to)
            list(GET _larecomp_sl_notice 2 _larecomp_sl_licence_for)
            if(EXISTS "${LARECOMP_STREAMLINE_KIT}/${_larecomp_sl_from}")
                larecomp_stage(larecomp "${_larecomp_sl_to}" licence OPTIONAL
                    SOURCE "${LARECOMP_STREAMLINE_KIT}/${_larecomp_sl_from}" LICENCE_FOR "${_larecomp_sl_licence_for}")
            endif()
        endforeach()
    endif()

    if(WIN32 AND TARGET larecomp_gpu)
        if(LARECOMP_XESS_KIT)
            # Verify the entire set before any of it is copied to the game folder.
            set(_larecomp_xess_verified "${CMAKE_CURRENT_BINARY_DIR}/xess-verified.stamp")
            add_custom_command(OUTPUT "${_larecomp_xess_verified}"
                COMMAND "${CMAKE_COMMAND}" "-Dkit_dir=${LARECOMP_XESS_KIT}"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyXess.cmake"
                COMMAND "${CMAKE_COMMAND}" -E touch "${_larecomp_xess_verified}"
                DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/VerifyXess.cmake"
                    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ReadDeps.cmake" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ReadXess.cmake"
                    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/deps.json"
                    "${LARECOMP_XESS_KIT}/bin/libxess.dll" "${LARECOMP_XESS_KIT}/bin/libxell.dll"
                    "${LARECOMP_XESS_KIT}/bin/libxess_fg.dll" "${LARECOMP_XESS_KIT}/LICENSE.txt"
                    "${LARECOMP_XESS_KIT}/third-party-programs.txt"
                VERBATIM)
            add_custom_target(larecomp_verify_xess DEPENDS "${_larecomp_xess_verified}")
            foreach(pair "libxess.dll;sr" "libxell.dll;low_latency" "libxess_fg.dll;frame_generation")
                list(GET pair 0 dll)
                list(GET pair 1 group)
                larecomp_stage(larecomp "${dll}" dll GROUP "${group}"
                    SOURCE "${LARECOMP_XESS_KIT}/bin/${dll}" VERIFY larecomp_verify_xess)
            endforeach()
            larecomp_stage(larecomp xess_license.txt licence GROUP notices LICENCE_FOR "libxe*.dll"
                SOURCE "${LARECOMP_XESS_KIT}/LICENSE.txt" VERIFY larecomp_verify_xess)
            larecomp_stage(larecomp xess_third_party_programs.txt licence GROUP notices LICENCE_FOR "libxe*.dll"
                SOURCE "${LARECOMP_XESS_KIT}/third-party-programs.txt" VERIFY larecomp_verify_xess)
        else()
            # Switching the kit off in an existing build removes its previously staged files.
            larecomp_unstage(larecomp libxess.dll libxell.dll libxess_fg.dll
                xess_license.txt xess_third_party_programs.txt)
        endif()
    endif()

    # NGX searches the executable folder for the Linux runtime.
    if(LARECOMP_DLSS_LINUX_KIT)
        cmake_path(GET LARECOMP_DLSS_LINUX_RUNTIME FILENAME _larecomp_dlss_runtime_name)
        larecomp_stage(larecomp "${_larecomp_dlss_runtime_name}" dll SOURCE "${LARECOMP_DLSS_LINUX_RUNTIME}")
        cmake_path(GET LARECOMP_DLSS_LINUX_RR_RUNTIME FILENAME _larecomp_dlss_rr_runtime_name)
        larecomp_stage(larecomp "${_larecomp_dlss_rr_runtime_name}" dll SOURCE "${LARECOMP_DLSS_LINUX_RR_RUNTIME}")
        larecomp_stage(larecomp nvidia_dlss_license.txt licence LICENCE_FOR "${_larecomp_dlss_runtime_name}"
            SOURCE "${LARECOMP_DLSS_LINUX_KIT}/LICENSE.txt")
    endif()

    if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/D3D12")
        larecomp_stage(larecomp D3D12 data DIRECTORY SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/assets/D3D12")
    endif()

    if(APPLE)
        set(LARECOMP_DXC_MACOS_LIB "" CACHE FILEPATH "Local macOS DXC library for shader pack builds")
        if(LARECOMP_DXC_MACOS_LIB)
            if(NOT EXISTS "${LARECOMP_DXC_MACOS_LIB}")
                message(FATAL_ERROR "LARECOMP_DXC_MACOS_LIB does not exist")
            endif()
            larecomp_stage(larecomp D3D12/libdxcompiler.dylib dll SOURCE "${LARECOMP_DXC_MACOS_LIB}")
            larecomp_stage(larecomp D3D12/LICENSE-LLVM.txt licence LICENCE_FOR D3D12/libdxcompiler.dylib
                SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/assets/D3D12/LICENSE-LLVM.txt")
            larecomp_stage(larecomp D3D12/LICENCE-MIT.txt licence LICENCE_FOR D3D12/libdxcompiler.dylib
                SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/assets/D3D12/LICENCE-MIT.txt")
        endif()
    endif()

    if(NOT WIN32 AND NOT APPLE)
        # The shader pack builder loads the Linux compiler from the D3D12
        # subdirectory as on Windows. The Windows DLLs are absent here.
        if(NOT DEFINED LARECOMP_DXC_LINUX_LIB)
            include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/FetchDxcLinux.cmake")
        endif()
        if(LARECOMP_DXC_LINUX_LIB)
            larecomp_stage(larecomp D3D12/libdxcompiler.so dll SOURCE "${LARECOMP_DXC_LINUX_LIB}")
            if(LARECOMP_DXC_LINUX_LICENCE)
                larecomp_stage(larecomp D3D12/LICENSE-LLVM.txt licence LICENCE_FOR D3D12/libdxcompiler.so
                    SOURCE "${LARECOMP_DXC_LINUX_LICENCE}")
            endif()
            if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/D3D12/LICENCE-MIT.txt")
                larecomp_stage(larecomp D3D12/LICENCE-MIT.txt licence LICENCE_FOR D3D12/libdxcompiler.so
                    SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/assets/D3D12/LICENCE-MIT.txt")
            endif()
        endif()
    endif()

    # The Windows executable embeds these as resources; Linux and the Mac read them beside the executable.
    if(NOT WIN32)
        larecomp_stage(larecomp assets/achievements.toml data SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/src/achievements.toml")
        larecomp_stage(larecomp keycaps data DIRECTORY SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/src/keycaps")
    endif()

    larecomp_stage(larecomp "$<TARGET_FILE_NAME:larecomp_online_tool>" program)
    larecomp_stage(larecomp install-manifest.json data)
    larecomp_generate_install_manifest(larecomp)
    endif()

    # Floating-point contraction and the CPU level, for the targets that hold the guest code and
    # the host code it calls: larecomp (the executable's own sources and the SDK's entry point
    # sources), larecomp_recompiled (the generated code, an OBJECT library made by
    # rexglue_setup_target) and larecomp_gpu (src/gpu, which the guest thread also runs). Not for
    # the SDK libraries (prebuilt), Plume, the shader pack builder, the standalone servers and the
    # start-up check: those have to run on any x86-64 CPU.
    #  * -ffp-contract=off, at every level. With FMA available, Clang may fuse a separate multiply
    #    and add into one instruction, which rounds once where the console's code rounds twice (an
    #    fmul then an fadd) and so changes results, physics included. The console's own fused
    #    multiply-adds are explicit std::fma calls in the generated code and stay fused. At baseline
    #    there is no FMA to fuse into, so this changes no code there.
    #  * -march for a non-baseline package level. Nothing else: no -ffast-math.
    # Order on the compile line: the SDK's -msse4.1 (rexglue_apply_target_settings) comes first, then
    # these, which target_compile_options appends in the order the targets get them; a source's own
    # COMPILE_OPTIONS (-fasync-exceptions, -gline-tables-only of the generated code) follow. Clang
    # takes the last -march, and -msse4.1 only adds a feature that x86-64-v3 has, so the order does
    # not matter (checked with -dM -E: both orders enable AVX2, FMA, BMI1/2, MOVBE, LZCNT, F16C).
    # Only C++ sources get them (not the .rc). With clang-cl the flags go through /clang:.
    set(_larecomp_cpu_flags -ffp-contract=off)
    if(NOT LARECOMP_CPU_LEVEL STREQUAL "baseline")
        list(APPEND _larecomp_cpu_flags -march=${LARECOMP_CPU_LEVEL})
    endif()
    if(CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        list(TRANSFORM _larecomp_cpu_flags PREPEND "/clang:")
    endif()
    foreach(_larecomp_cpu_target larecomp larecomp_recompiled larecomp_gpu)
        if(TARGET ${_larecomp_cpu_target})
            target_compile_options(${_larecomp_cpu_target} PRIVATE
                "$<$<COMPILE_LANGUAGE:CXX>:${_larecomp_cpu_flags}>")
        endif()
    endforeach()
    if(TARGET larecomp_recompiled AND _translated_flags)
        target_compile_options(larecomp_recompiled PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${_translated_flags}>")
    endif()

    # The CPU targets the log reports, and the check that stops the
    # executable on a CPU that lacks it, before any code compiled with -march runs (including the
    # static initializers of those files). Its own OBJECT library so that it gets none of the
    # flags above; its objects are linked into the executable directly (an archive would drop it:
    # nothing references the start-up hook).
    add_library(larecomp_cpuguard OBJECT src/cpu_guard.cpp)
    target_include_directories(larecomp_cpuguard PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    if(LARECOMP_CPU_LEVEL STREQUAL "x86-64-v3")
        target_compile_definitions(larecomp_cpuguard PRIVATE LARECOMP_CPU_LEVEL_V3=1)
    elseif(LARECOMP_CPU_LEVEL STREQUAL "x86-64-v4")
        target_compile_definitions(larecomp_cpuguard PRIVATE LARECOMP_CPU_LEVEL_V4=1)
    endif()
    add_executable(larecomp_cpu_requirements_test EXCLUDE_FROM_ALL src/cpu_requirements_test.cpp)
    add_executable(larecomp_translated_cpu_test EXCLUDE_FROM_ALL src/translated_cpu_test.cpp)
    target_compile_definitions(larecomp_translated_cpu_test PRIVATE
        LARECOMP_TEST_CMAKE="${CMAKE_COMMAND}"
        LARECOMP_TEST_COMPILER="${CMAKE_CXX_COMPILER}"
        LARECOMP_TEST_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/cmake/tests/translated_cpu_test.cmake")
    if(LARECOMP_PUBLIC_ARCHIVE_ONLY)
        larecomp_public_archive()
    else()
        if(LARECOMP_PUBLIC_ARCHIVE)
            larecomp_use_archived_libraries()
        endif()
        target_sources(larecomp PRIVATE $<TARGET_OBJECTS:larecomp_cpuguard>)
    endif()
    message(STATUS "larecomp: CPU level ${LARECOMP_CPU_LEVEL}")

    if(LARECOMP_ASAN)
        include(cmake/LarecompAsan.cmake)
    endif()

    larecomp_apply_thinlto_project_targets("${CMAKE_SOURCE_DIR}")
endif()

# Every test executable (larecomp_*_test, any directory) gets src/ as its LAST include directory: shared headers include
# "settings/immortal.h" and similar from src/, and tests that list only their own folder or a stubs folder stopped building when they
# did (found 11-25 when the landing build started building every test target). Folders listed earlier (stubs) still win.
function(larecomp_tests_include_src dir)
  get_property(_targets DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
  foreach(_t IN LISTS _targets)
    if(_t MATCHES "^larecomp_.*_test$")
      get_target_property(_type ${_t} TYPE)
      if(_type STREQUAL "EXECUTABLE")
        target_include_directories(${_t} PRIVATE "${CMAKE_SOURCE_DIR}/src")
        # A test must not reach the official server (mc_engine/online/server_alias_lookup.h).
        target_compile_definitions(${_t} PRIVATE LARECOMP_TEST_BUILD)
      endif()
    endif()
  endforeach()
  get_property(_subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
  foreach(_s IN LISTS _subdirs)
    larecomp_tests_include_src("${_s}")
  endforeach()
endfunction()
larecomp_tests_include_src("${CMAKE_SOURCE_DIR}")

# Built wheels, cars and characters are kept between boots
# (modloader/build_cache.h), and what builds them is this folder: its signature is part of their key, so an edit here makes
# the next start build them again and any other rebuild leaves them alone. An
# edit, a new file or a removed one configures again.
file(GLOB_RECURSE LARECOMP_MODLOADER_FILES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/mc_engine/modloader/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/mc_engine/modloader/*.h")
list(SORT LARECOMP_MODLOADER_FILES)
set(larecomp_modloader_listing "")
foreach(larecomp_file IN LISTS LARECOMP_MODLOADER_FILES)
    file(SHA256 "${larecomp_file}" larecomp_file_hash)
    file(RELATIVE_PATH larecomp_file_name "${CMAKE_CURRENT_SOURCE_DIR}" "${larecomp_file}")
    string(APPEND larecomp_modloader_listing "${larecomp_file_name} ${larecomp_file_hash}\n")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${larecomp_file}")
endforeach()
string(SHA256 LARECOMP_MODLOADER_HASH "${larecomp_modloader_listing}")
set_property(SOURCE src/mc_engine/modloader/modloader.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS "LARECOMP_MODLOADER_HASH=\"${LARECOMP_MODLOADER_HASH}\"")

# The process start clock has a portable unavailable result.
add_executable(larecomp_process_uptime_test EXCLUDE_FROM_ALL
    src/os/process_uptime_test.cpp src/os/process_uptime.cpp)
target_compile_features(larecomp_process_uptime_test PRIVATE cxx_std_20)
