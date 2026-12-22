#pragma once
// LARecomp settings declared through REX_SETTING.
// All setting owners share the scope "larecomp". Members retain
// the names players know, so `larecomp.<name>` is the full name and `<name>` stays an alias (RegisterAll).

#include <string>

#include <rex/setting.h>
#include <rex/types.h>
#include "settings/immortal.h"

namespace larecomp::settings {

class GarageSettings final : public rex::SettingOwner {
 public:
  GarageSettings() : SettingOwner("larecomp") {}

  REX_SETTING(bool, capture_vinyl_shapes, false, "Hands-free: force-load every vinyl shape a few at a time, hash each, and "
    "build the full ShapeIdx->hash map in vinyls/vinyl_shape_hashes.txt (+ .json) "
    "— no manual browsing. Enter the Vinyl editor (main menu, not a picker grid), "
    "then toggle ON; it sweeps all ~894 shapes over a few seconds and logs when "
    "done. Join the hashes to the DDS the texture dumper already wrote.", rex::kDebugOnly);

  REX_SETTING(bool, dump_vinyl_shapes, false, "Dump the vinyl shape catalog (every ShapeIdx -> source bitmap filename + "
    "texture header) to <exe dir>/vinyls/vinyl_shapes.json. Enter the Vinyl editor "
    "once so the shape library loads, then toggle ON; it fires once and flips back "
    "OFF. Used to build the image->vinyl decomposer's brush set.", rex::kDebugOnly);

  REX_SETTING(bool, extra_vinyl_layers, false, "Raise the front/rear BUMPER vinyl caps from 16 to 31 layers each "
    "(64/64/64/31/31). Top and side caps stay at 64 because MCLA's vinyl "
    "composite pipeline hard-caps a single surface at 64 layers (fixed-64 "
    "work-area buffers; >64 overflows and crashes). Bumpers stay <=64 and keep "
    "their 5-bit save field, so existing garage/online cars are 100% compatible.", rex::kDebugOnly, rex::kRequiresRestart);

  REX_SETTING(bool, mod_bodykits, true, "Line N of a car's `body` part shows wide body kit N-1 (widebody, spoiler_wide, "
    "hood_wide, door_l_wide, door_r_wide, trunk_wide index N-1). Shipped cars only "
    "have body_0/body_1 and are unaffected.", rex::kDebugOnly);

  REX_SETTING(bool, vinyl_auto_readback, true, "Fix: car vinyls only load outside the Vinyl Editor when GPU readback is on "
    "(the game builds the decal texture on the CPU from a GPU composite). This "
    "briefly enables the emulated GPU's resolve readback (d3d12_ or "
    "vulkan_readback_resolve) for ~1.5s around each vinyl (re)composite "
    "(garage entry / edits) so decals appear everywhere, while keeping readback "
    "OFF during racing for full performance. Leave ON.", rex::kDebugOnly);

  REX_SETTING(i32, vinyl_layers_per_frame, 32, "How many car vinyl layers the garage may draw in one frame while it builds "
    "a car's vinyl (MANAGE VEHICLES, Vinyl Editor). The game draws one a frame, "
    "so a car with 200+ layers takes several seconds to show its vinyl; with 32 "
    "it takes a handful of frames. 1 = the game's own pace.", rex::Range{1, 224});

  REX_SETTING(i32, vinyl_shape_prefetch, 16, "While a car's vinyl is being built, keep this many of the vinyl shapes the "
    "remaining layers use loaded ahead of time, so each shape is loaded once "
    "instead of every time the layers come back to it. Each shape is ~0.4 MB of "
    "streaming memory. 0 = the game's own loading (one shape at a time).", rex::Range{0, 64});

  REX_SETTING(bool, vinyl_trace, false, "Diagnostic: log car vinyl composites with '[vinyl]' and '[vinyl-gpu]' lines: each "
    "regen start and layer step, the work-area state, and each resolve, encode, lock and bind of a vinyl texture. Off: "
    "nothing is done. Live.", rex::kDebugOnly);

  REX_SETTING(bool, vinyl_delivery_probe, false, "Debug: complete the Hollywood delivery mission before the world loads "
    "so the delivery job can be started from a late-career save. This changes the save. Off: nothing is done. Live.",
    rex::kDebugOnly);

  REX_SETTING(bool, vinyl_finalize_guard, true, "Fix: when the vinyl finalize wait sees the engine update counter below the value stamped "
    "for its wait because the game's clock was reset, move the wait target to the current tick so the game's own six-tick wait starts "
    "again from the reset. Off: the game's own wait only. Leave ON.",
    rex::kDebugOnly);

  REX_SETTING(bool, vinyl_force_finalize_stall, false, "Debug: when a full livery regen of the player's car that started after a vehicle "
    "change (the delivery job car) reaches its finalize wait, zero the engine update counter the way the game's clock reset does. Off: "
    "nothing is changed. With vinyl_finalize_guard off this shows the long plain-car wait; with it on the wait restarts from the reset. "
    "The debug write races with the main thread's tick update, so an interleaved update can miss the reset.",
    rex::kDebugOnly);

};

inline larecomp::StaticImmortal<GarageSettings> g_garage_storage;
inline constexpr GarageSettings& g_garage = g_garage_storage.value;

constinit inline auto& capture_vinyl_shapes = g_garage.capture_vinyl_shapes;
constinit inline auto& dump_vinyl_shapes = g_garage.dump_vinyl_shapes;
constinit inline auto& extra_vinyl_layers = g_garage.extra_vinyl_layers;
constinit inline auto& mod_bodykits = g_garage.mod_bodykits;
constinit inline auto& vinyl_auto_readback = g_garage.vinyl_auto_readback;
constinit inline auto& vinyl_layers_per_frame = g_garage.vinyl_layers_per_frame;
constinit inline auto& vinyl_shape_prefetch = g_garage.vinyl_shape_prefetch;
constinit inline auto& vinyl_trace = g_garage.vinyl_trace;
constinit inline auto& vinyl_delivery_probe = g_garage.vinyl_delivery_probe;
constinit inline auto& vinyl_finalize_guard = g_garage.vinyl_finalize_guard;
constinit inline auto& vinyl_force_finalize_stall = g_garage.vinyl_force_finalize_stall;

}  // namespace larecomp::settings
