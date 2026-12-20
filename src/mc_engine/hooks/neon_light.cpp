//
// The car's neon underglow as a light of the renderer's deferred local light pass (src/gpu/neon_light.h has the story, the layout of what is read and the CHECKs; src/gpu/local_lights_sources.h
// makes the lights).
//
// The car effect object's lamp and neon update (sub_823553F8) ends by
// storing the exterior neon's colour (ExtNeonColor x ExtNeonIntensity x the pulse x the fade) and its enable byte in the light object at this + 560, whose geometry (four points of a tube, a matrix)
// sub_823511F8 filled. Whenever this hook runs the guest function, it then reads the object so the light pass uses the game's own colour, pulse (including the console's 30 Hz hold: mcla_fix_neon_30hz),
// day and night constants and fade. In mirror prep, a car already updated in the main view skips the duplicate guest call; a car seen only in the mirror gets its update there.
//
// The neon sampling code reads guest memory; the guest update it calls may write to it. While nothing wants it (NEON LIGHT off, or no pass) the sampling cost is one relaxed load; while it is wanted, a few dozen loads of guest memory a car and an update, and
// a mutex. The cockpit hook below changes only the lamp update's local visibility test; neon_pulse.cpp hooks a separate function.
//
// neon_light.h lists the guest offsets. The first lit vehicle's log line includes the tube data and how the four
// points are interpreted.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/hook.h>
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>
#include <rex/kernel/title_runtime.h>

#include <atomic>
#include <cstdint>

#include "gpu/light_points.h"
#include "gpu/neon_light.h"
#include "mc_engine/camera/camera_look.h"
#include "mc_engine/camera/final_camera.h"
#include "settings/larecomp_settings.h"
#include "rear_view_shared.h"
#include "hooks_internal.h"
#include "guest_timing.h"
#include "larecomp_log.h"
#include "larecomp_guest.h"

REX_EXTERN(__imp__rex_sub_823553F8);  // lamp and neon update (the neon's colour is its last step)

namespace {

namespace nl = larecomp::gpu::neon_light;

// Guest memory as neon_light.h ReadNeonCar reads it.
struct GuestMemory {
    const uint8_t* base;
    uint8_t U8(uint32_t addr) const { return base[addr]; }
    uint32_t U32(uint32_t addr) const { return ReadGuestU32(base, addr); }
    float F32(uint32_t addr) const { return ReadGuestF32(base, addr); }
};

std::atomic<bool> g_logged_first{false};
std::atomic<bool> g_logged_unplaced{false};

}  // namespace

// The guest normally skips the entire lamp update for a car hidden by the
// cockpit camera. Let the player's update run when its neon is needed; do not
// change the car's visibility byte, or any other car's update.
void Patch_NeonCockpitLamp(PPCRegister& car, PPCRegister& hidden) {
    const uint8_t* base = larecomp::guest::Membase();
    if (!base) return;
    const GuestMemory mem{base};
    hidden.u64 = nl::CockpitLampVisibility(mem, car.u32, larecomp::gpu::light_points::kPlayerVehiclePtr,
                                          nl::Wanted(), hidden.u8, [] { return mc::final_camera::PlayerCarCabin(); });
}

// Do not rerun the game's lamp and neon update for a car the main view already prepared.
extern "C" REX_FUNC(rex_sub_823553F8) {
    const uint32_t self = ctx.r3.u32;
    const bool trace = larecomp::settings::rearview_lamp_update_trace.Get();
    const bool ran = larecomp::rearview_shared::RunLampUpdate(
        larecomp::rearview_shared::g_main_view_lamp_updates, self,
        larecomp::rearview_shared::g_mirror_prep_active,
        larecomp::rearview_shared::g_skip_mirror_prep_light_update,
        [&] { __imp__rex_sub_823553F8(ctx, base); },
        trace ? &larecomp::rearview_shared::g_lamp_update_counter : nullptr);
    if (!ran) return;

    const mc::guest_timing::Scope timing(mc::guest_timing::Section::kLights);
    if (!base || !nl::Wanted()) return;
    const GuestMemory mem{base};
    nl::NeonCar car;
    if (!nl::ReadNeonCar(mem, self, ReadGuestU32(base, larecomp::gpu::light_points::kPlayerVehiclePtr), &car)) return;
    nl::Global().Note(car);

    if (trace && car.player) {
        nl::Tube tube;
        const bool placed = nl::ResolveTube(car, &tube);
        LARECOMP_APP_INFO("[neon-trace] rig={} hidden={} enabled={} colour=({:.5f},{:.5f},{:.5f}) pulse={:.5f} placed={} car=({:.3f},{:.3f},{:.3f}) tube=({:.3f},{:.3f},{:.3f})-({:.3f},{:.3f},{:.3f})",
                          CurrentCameraRig(), mem.U8(self + nl::kThisHidden), car.on,
                          car.colour[0], car.colour[1], car.colour[2], car.pulse, placed,
                          car.car_matrix[12], car.car_matrix[13], car.car_matrix[14],
                          tube.a[0], tube.a[1], tube.a[2], tube.b[0], tube.b[1], tube.b[2]);
    }

    // The first car whose neon is lit, and the first whose tube the four points do not place: one line each (the log says N1 at once).
    if (car.on && nl::Brightest(car.colour) > 0.0f) {
        nl::Tube tube;
        const bool placed = nl::ResolveTube(car, &tube);
        if (placed ? !g_logged_first.exchange(true, std::memory_order_relaxed) : !g_logged_unplaced.exchange(true, std::memory_order_relaxed)) {
            LARECOMP_APP_INFO("{}", nl::FormatLine(car, tube, placed));
        }
    }
}
#endif  // REXGLUE_HAS_XEO3_TARGET
