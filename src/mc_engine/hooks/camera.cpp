// Gameplay camera: FOV scale, the chase camera smoothing that holds above
// 30 FPS, and the free-fly debug camera.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include "settings/larecomp_settings.h"
#include <rex/xam/input.h>
#include <rex/hid/input_system.h>
#include <rex/kernel/title_runtime.h>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#endif
#include "imgui.h"

#include "hooks.h"
#include "hooks_internal.h"
#include "mc_engine/camera/camera_orbit_core.h"
#include "mc_engine/camera/camera_boom_filter_core.h"
#include "mc_engine/camera/camera_look.h"
#include "mc_engine/camera/camera_shake_core.h"
#include "mc_engine/camera/final_camera.h"
#include "mc_engine/camera/menu_camera.h"
#include "mc_engine/input/menu_mouse.h"
#include "mc_engine/input/pad_response.h"
#include "mc_engine/input/mouse_look.h"
#include "mc_engine/input/mouse_look_core.h"
#include "mc_engine/keyboard_native.h"
#include "mc_engine/core/logging.h"
#include "larecomp_guest.h"
#include "../sdk_access.h"


// Free-fly camera host state (see Patch_DebugCam). Angles are seeded from the
// camera on activation, then integrated from the right stick each frame. The
// world position lives in guest memory at +0x50 and is read/written in place.
static bool g_freecam_seeded = false;
static float g_freecam_yaw = 0.0f;
static float g_freecam_pitch = 0.0f;

// Mouse-look for the free-fly camera. The raw counts come from the shared mouse module (mouse_look.h: the window's relative mouse mode, a listener that sums the motion
// events, the same on Windows, Linux and the Steam Deck; nothing is recentred by hand any more). While this camera asks (every tick it runs), relative mode is on whatever
// the active device is (it is a tool) as long as the window has the focus and no overlay (F4, the console) wants the mouse, and the gameplay camera's mouse look stands aside.
// The counts are fed into yaw/pitch as a displacement (no dt scaling: they are already per tick). Independent of mnk_mode, so it does not hijack the pad. Sign matches
// the right-stick path: mouse right = look right (yaw down), mouse up = look up (pitch down). Caller clamps pitch afterward. debug_cam_mouse is the master on/off.
static void FreecamMouseUpdate(bool active, float& yaw, float& pitch) {
    if (!active || !larecomp::settings::debug_cam_mouse.Get()) return;
    larecomp::mouselook::Want(larecomp::mouselook::Client::DebugCam);
    float dx = 0.0f, dy = 0.0f;
    if (!larecomp::mouselook::Take(larecomp::mouselook::Client::DebugCam, dx, dy)) return;
    const float s = static_cast<float>(larecomp::settings::debug_cam_mouse_sens.Get());
    yaw -= dx * s;
    pitch += dy * s;
}

// Normalize an XInput thumbstick axis (int16, -32768..32767, centered at 0) to
// [-1, 1] with a small radial deadzone. XInput convention: up/right = positive.
static float NormalizeStick(int16_t raw) {
    float v = float(raw) / 32767.0f;
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    if (v < 0.15f && v > -0.15f) return 0.0f;
    return v;
}

// Gate bypass so the free-fly camera runs during live gameplay. In sub_822C0320
// the dcam manager block only executes when there is no gameplay camera source
// (r29 == 0, menus) or the photo-mode-active byte is set; in normal gameplay it
// is skipped, so Patch_DebugCam never fires. Hook at the gate compare
// (0x822C0644); returning true jumps straight to the manager block
// (0x822C065C), the same target as the gate-passed path (skipped instructions
// are loads/compares only). Only bypasses when the free camera is requested, so
// photo mode is untouched when debug_cam = off.
bool Patch_DebugCamGate() {
    return larecomp::settings::debug_cam.Get() == "free";
}

// Free-fly camera driver. Hook at 0x822C0668: r3 = dcam manager (from
// camsys+0x33C, already null-checked), right before the manager's per-frame
// update (sub_82502E18) which in turn updates the active camera.
//
// The manager's active camera index (mgr+0, big-endian u32) selects slot
// mgr+8+index*4; index 0 (mgr+8) is the free-fly camera — its update
// (sub_82536288 -> sub_82537450) integrates position from velocity and rebuilds
// its orientation matrix every frame from scalar angles, so driving those
// scalars + position is enough to fly it. Camera object layout (offsets from
// the object pointer):
//   +0x3C float  yaw   (added to +0x38, which we keep 0)
//   +0x40 float  pitch
//   +0x50 vec4   velocity (added into position each frame; we zero it and set
//                 position directly)
//   +0x100 vec4  position [x, y, z, w]
// The game rebuilds orientation as a yaw about +Y (sub_82202E38), i.e. Y is up.
// We keep yaw/pitch/position in host state and drive them from the sticks.
void Patch_DebugCam(PPCRegister& r3) {
    MenuCam_NoteManagerView();  // This path also runs for native photo mode with debug_cam off.
    auto* base = larecomp::guest::Membase();
    if (!base) return;

    uint32_t mgr = static_cast<uint32_t>(r3.u64);

    if (larecomp::settings::debug_cam.Get() != "free") {
        // Release: cut the blend back to the gameplay camera immediately.
        if (ReadGuestF32(base, mgr + 860) > 0.0f) {
            WriteGuestF32(base, mgr + 860, 0.0f);
        }
        g_freecam_seeded = false;
        FreecamMouseUpdate(false, g_freecam_yaw, g_freecam_pitch);  // release cursor
        return;
    }

    // Force the free-fly camera (index 0) active and fully blended in.
    base[mgr + 0] = 0;
    base[mgr + 1] = 0;
    base[mgr + 2] = 0;
    base[mgr + 3] = 0;
    WriteGuestF32(base, mgr + 860, 1.0f);
    // mgr+856 gates the per-frame camera update in sub_82502E18 (the call that
    // rebuilds the orientation matrix at +0xD0 from our angles). It is 1 in the
    // ctor but cleared outside photo mode, freezing the orientation. Force it on.
    base[mgr + 856] = 1;

    uint32_t cam = ReadGuestU32(base, mgr + 8);
    if (!cam) return;

    // Kill the camera's internal look input so the update (sub_82536288) does
    // not overwrite our yaw at +0x3C from the (unfed) photo-mode input source.
    WriteGuestU32(base, cam + 0x68, 0);

    // Seed our angle state from the camera's current orientation on activation
    // so the view does not jump. Position lives at +0x50 and is read fresh each
    // frame (below), so it needs no host-side seed.
    if (!g_freecam_seeded) {
        g_freecam_yaw = ReadGuestF32(base, cam + 0x3C);
        g_freecam_pitch = ReadGuestF32(base, cam + 0x40);
        g_freecam_seeded = true;
    }

    float dt = ReadGuestF32(base, 0x827D755C);  // clock+0x5C: raw frame dt
    if (dt <= 0.0f || dt > 0.25f) dt = 1.0f / 60.0f;

    // Read the pad straight from the host input system (the guest ioPad globals
    // are ambiguous). XInput axes: up/right positive, int16 range.
    float lx = 0.0f, ly = 0.0f, rx = 0.0f, ry = 0.0f;
    if (auto* isys = larecomp::sdk::Input()) {
        if (auto reading = isys->GetState(0)) {
            const rex::hid::PadState& pad = reading->state;
            lx = NormalizeStick(pad.thumb_lx);
            ly = -NormalizeStick(pad.thumb_ly);  // stick up = forward
            rx = -NormalizeStick(pad.thumb_rx);  // stick right = look right
            ry = -NormalizeStick(pad.thumb_ry);  // stick up = look up
        }
    }

    float sens = static_cast<float>(larecomp::settings::debug_cam_sens.Get());
    float speed = static_cast<float>(larecomp::settings::debug_cam_speed.Get());

    // Look: integrate the right stick into yaw/pitch and write them back; the
    // game rebuilds the orientation matrix (+0xD0) from these each frame.
    g_freecam_yaw += rx * sens * dt;
    g_freecam_pitch += ry * sens * dt;
    // Add mouse look on top of the stick (displacement, no dt).
    FreecamMouseUpdate(true, g_freecam_yaw, g_freecam_pitch);
    if (g_freecam_pitch > 1.5f) g_freecam_pitch = 1.5f;
    if (g_freecam_pitch < -1.5f) g_freecam_pitch = -1.5f;
    WriteGuestF32(base, cam + 0x38, 0.0f);
    WriteGuestF32(base, cam + 0x3C, g_freecam_yaw);
    WriteGuestF32(base, cam + 0x40, g_freecam_pitch);

    // Move: the world position is the vec3 at +0x50 (x, y=height, z). Read it
    // fresh (so the native button controls LB/RB/LT/RT still add in), advance it
    // along the view direction from the left stick, and write it back. Y is up
    // (orientation is a yaw about Y).
    float cy = std::cos(g_freecam_yaw), sy = std::sin(g_freecam_yaw);
    float cp = std::cos(g_freecam_pitch), sp = std::sin(g_freecam_pitch);
    float fwd_x = cp * sy, fwd_y = sp, fwd_z = cp * cy;  // forward (yaw+pitch)
    float right_x = cy, right_z = -sy;                   // horizontal strafe
    float step = speed * dt;

    float px = ReadGuestF32(base, cam + 0x50);
    float py = ReadGuestF32(base, cam + 0x54);
    float pz = ReadGuestF32(base, cam + 0x58);
    px += (fwd_x * ly + right_x * lx) * step;
    py += (fwd_y * ly) * step;
    pz += (fwd_z * ly + right_z * lx) * step;
    WriteGuestF32(base, cam + 0x50, px);
    WriteGuestF32(base, cam + 0x54, py);
    WriteGuestF32(base, cam + 0x58, pz);

    // Hand the pose to the menu-camera module so menu_cam_dump can emit the spot
    // you are flying at (position + look direction) as a front-end camera line.
    MenuCam_NoteFreecam(px, py, pz, g_freecam_yaw, g_freecam_pitch);
}

// How far this camera tick is into the pause screen's shot of the car, and the shot's field of view. The game
// computes both just before the field of view is scaled; a tick without the blend leaves them at zero.
static double g_shot_weight = 0.0;
static double g_shot_fov = 0.0;

void Patch_PauseShotFov(PPCRegister& f31, PPCRegister& r29) {
    auto* base = larecomp::guest::Membase();
    g_shot_weight = f31.f64;
    g_shot_fov = ReadGuestF32(base, r29.u32 + 4404);
}

// The player camera's active state, noted where the game reads this tick's field of view from it (sub_822AFA30 is cam+16, +48, +168).
// The camera's number stays the driving view's in the garage, so the number alone cannot say what is being filmed. The move between two
// states (camTransitionCS, sub_8271F438) keeps them at +192 and +196 and its weight at +204.
static larecomp::camorbit::CameraStateFacts g_camera_state;

void Patch_CameraStateClass(PPCRegister& r31) {
    auto* base = larecomp::guest::Membase();
    const uint32_t cam = ReadGuestU32(base, r31.u32 + 880);
    const uint32_t state = ReadGuestU32(base, ReadGuestU32(base, cam + 16) + 48);
    g_camera_state = {ReadGuestU32(base, state)};
    if (g_camera_state.state != larecomp::camorbit::kCamStateBlend) return;
    const uint32_t from = ReadGuestU32(base, state + 192), to = ReadGuestU32(base, state + 196);
    if (from) g_camera_state.from = ReadGuestU32(base, from);
    if (to) g_camera_state.to = ReadGuestU32(base, to);
    g_camera_state.weight = ReadGuestF32(base, state + 204);
}

void Patch_FOVScale(PPCRegister& f1, PPCRegister& r24) {
    const double scale = larecomp::camorbit::FovScaleForCamera(r24.s32, g_camera_state, larecomp::settings::fov_1p_scale.Get(),
                                                               larecomp::settings::fov_3p_scale.Get());
    f1.f64 = larecomp::camorbit::FovForView(f1.f64, scale, g_shot_weight, g_shot_fov);
    g_shot_weight = 0.0;
}

// BadassBaboon's Recomp Adjustments:
// Continuous-time exponential decay for chase camera smoothing factors.
// In sub_82320298 (mcPlayerCamera::Update):
//   0x82320468 - f13 is the camera position chase/lag factor S1
//   0x823204F4 - f0  is the camera look-at / orientation factor S2
//
// On 30 FPS console the engine multiplied the raw profile factor by 0.5 and stepped once per update:
//   S(dt) = 1 - (1 - 0.5 * S_raw) ^ (30 * dt * scale)
// The engine ALREADY halves this factor itself when the frame rate is under
// 60, at 0x82320460:
//
//   82320454  comparison of r11 with 0x3C     ; r11 = round(1/dt), the frame rate
//   8232045c  float read from r11+0xE0 into f13     ; f13 = the raw tune value
//   82320460  branch to loc_82320468  ; >= 60 fps? leave it alone
//   82320464  float product in f13      ; else f13 = tune * 0.5
//   82320468  <-- both camera hooks land here
//
// So the value arriving in the hook is the raw tune above 60 fps and half the
// tune below it. Multiplying by 0.5 unconditionally therefore quartered the
// factor whenever the measured rate dipped under 60, and doubled it back the
// moment it recovered. Around the 60 fps boundary that flips every frame,
// which is the camera jitter seen while drifting, sliding and doing donuts:
// exactly the moments where the frame rate wobbles across the threshold.
//
// Halving only when the engine did not reproduces the console reference curve
// continuously across the boundary.
static bool EngineAlreadyHalvedCameraFactor(const uint8_t* base) {
    const float fps = ReadGuestF32(base, kGuestFrameRate);
    // fctiwz after the +/- 0.5 bias is round-half-away-from-zero.
    const int fps_i = static_cast<int>(fps >= 0.0f ? fps + 0.5f : fps - 0.5f);
    return fps_i < 60;
}

// The console curve in continuous time: the per-frame fraction k30 of the 30 FPS
// console, for a frame of dt seconds. Exactly k30 at dt = 1/30 and scale = 1.
static double FilterAtFrameTime(double k30, double dt, double scale) {
    return 1.0 - std::pow(1.0 - k30, dt * 30.0 * scale);
}

static void ApplyCameraSmoothing(PPCRegister& reg) {
    if (!larecomp::settings::smooth_chase_cam.Get()) return;

    auto* base = larecomp::guest::Membase();
    if (!base) return;

    const float dt = ReadGuestF32(base, kGuestFrameDelta);
    const double raw_k = reg.f64;
    if (raw_k <= 0.0 || raw_k >= 1.0 || dt <= 0.0f) return;

    const double k30 = EngineAlreadyHalvedCameraFactor(base) ? raw_k : 0.5 * raw_k;
    const double scale = larecomp::settings::chase_cam_smoothing_factor.Get();
    reg.f64 = FilterAtFrameTime(k30, dt, scale);
}

void MCLACameraPosSmoothing(PPCRegister& f13) {
    ApplyCameraSmoothing(f13);
}

void MCLACameraLookAtSmoothing(PPCRegister& f0) {
    ApplyCameraSmoothing(f0);
}

// The boom's own two filters, in sub_8231D3A8 (camBoomCS's frame build, called
// by sub_82320298 after the Velocity/Accel factors above are used). Each frame
// it moves the up vector (cs+272) by OrientationFilter (tune+216) and the
// heading (cs+384) by DirectionFilter (tune+220) of the way to their targets: a
// fixed fraction per frame, so the camera got stiffer with the frame rate and
// swayed with the frame time. Unlike Velocity/Accel the game never halves them
// below 60 FPS: on the console they ran at k per frame at 30 FPS, so that is
// the curve used here, the same one as the two factors above.
//
//   8231D814  float read from r10+216 into f13  ; OrientationFilter
//   8231D81C  float read from r10+220 into f9  ; DirectionFilter
//   8231D820  float difference in f8   ; <-- hook; f8 = 1 - k, then f5 = f8 * snap + k
//   8231D824  float difference in f7
//
// The function takes a snap argument (0 in a normal update, up to 1.0 to put the
// states on their targets). Replacing k before the game blends it with the snap
// keeps a cut a cut: k stays below 1, so f5 = (1 - k) * 1 + k is still 1.
// OrientationFactor at tune+212 is a static blend between world up and the
// car's up, not a filter, and is left alone.
//
// f1 is the dt sub_8271F020 handed back at the top of the function (the unscaled
// clock delta when cs+184 is set, else the scaled one), the same dt the function
// ramps cs+400 by. Nothing writes f1 before the hook.
//
// chase_cam_smoothing_factor is not applied here: it has always scaled the
// position and look-at smoothing above, and players set it for those. Scaling
// these two by it as well made a factor of 0.2 turn the up vector and the
// heading 5 times slower than the console. They follow the console's curve.
static void ScaleBoomFilter(PPCRegister& reg, double dt) {
    const double k = reg.f64;
    if (k <= 0.0 || k >= 1.0) return;
    // Rounded like the lfs the game did, so the blend below behaves as it does
    // for any tune value.
    reg.f64 = static_cast<float>(FilterAtFrameTime(k, dt, 1.0));
}

void MCLACameraBoomFilters(PPCRegister& f13, PPCRegister& f9, PPCRegister& f1) {
    if (!larecomp::settings::smooth_chase_cam.Get()) return;

    const double dt = f1.f64;
    if (!(dt > 0.0)) return;

    ScaleBoomFilter(f13, dt);
    ScaleBoomFilter(f9, dt);
}

// The boom's position filter, in sub_82320298: previous + (target - previous) * k per axis, in the car's axes, once per update. The previous
// position is a place in the world, so the camera trails the car by speed x dt x (1 - k) / k and every uneven frame moved the eye against
// the cabin. The target is shifted by the uneven part (camera_boom_filter_core.h has the rule).
//
//   82321014  vsubfp128 v12,v63,v0    ; <-- hook; v0 previous and v63 target, both in the car's axes
//   82321018  vmaddfp   v11,v12,v13,v0  ; v13 = k
//
// r31 is the boom, its car frame at +256 (right, up, back, position); f26 is the dt sub_8271F020 returned at the top of the function,
// the time step the car's movement of this update was made with.
void MCLACameraBoomPosition(PPCRegister& r31, PPCRegister& f26, PPCVRegister& v0, PPCVRegister& v13, PPCVRegister& v63) {
    // Vector lanes are reversed in the host's registers: x is f32[3].
    if (r31.u32) {
        const float share[3] = {v13.f32[3], v13.f32[2], v13.f32[1]};
        float add[3];
        MouseLookBeforeBoomFilter(r31.u32, share, add);
        for (uint32_t axis = 0; axis < 3; ++axis) v0.f32[3 - int(axis)] += add[axis];
    }
    if (!larecomp::settings::smooth_chase_cam.Get()) return;
    auto* base = larecomp::guest::Membase();
    const uint32_t cs = r31.u32;
    const double dt = f26.f64;
    if (!base || !cs || !(dt > 0.0)) return;

    float car[3];
    for (uint32_t i = 0; i < 3; ++i) car[i] = ReadGuestF32(base, cs + 304 + 4 * i);

    // A player has a few booms (the views), all on the camera tick's thread.
    struct Boom {
        uint32_t cs = 0;
        larecomp::camboom::BoomMotion motion;
        std::chrono::steady_clock::time_point last{};
    };
    static Boom booms[16];
    const auto now = std::chrono::steady_clock::now();
    Boom* b = &booms[0];
    for (Boom& e : booms) {
        if (e.cs == cs) { b = &e; break; }
        if (e.last < b->last) b = &e;
    }
    const bool fresh = b->cs == cs && now - b->last < std::chrono::milliseconds(200);
    b->cs = cs;
    b->last = now;
    float moved[3];
    if (!b->motion.Take(car, dt, fresh, moved)) return;

    // Vector lanes are reversed in the host's registers: x is f32[3].
    for (uint32_t axis = 0; axis < 3; ++axis) {
        const uint32_t row = cs + 256 + 16 * axis;
        float along = 0.0f;
        for (uint32_t i = 0; i < 3; ++i) along += moved[i] * ReadGuestF32(base, row + 4 * i);
        const int lane = 3 - int(axis);
        v63.f32[lane] = larecomp::camboom::SteadyTarget(v13.f32[lane], v63.f32[lane], along, dt, b->motion.average);
    }
}

// The camera shake's generator: sub_82314E58, three calls per live shake from sub_82315000. It advances its wave phases (r4) by the time step
// (f3) and writes waves plus a fresh random jolt, times the amplitude, to r3. The jolts came once per update, so more often the higher the
// frame rate; above 30 updates a second the output is now taken at the console's 30 steps a second and held (camera_shake_core.h). The
// phases still advance every update.
REX_EXTERN(__imp__rex_sub_82314E58);
extern "C" REX_FUNC(rex_sub_82314E58) {
    if (!larecomp::settings::scale_camera_shake.Get()) {
        __imp__rex_sub_82314E58(ctx, base);
        return;
    }
    const uint32_t out = ctx.r3.u32, phases = ctx.r4.u32;
    const double dt = ctx.f3.f64;
    // dt follows the game's time scale when the camera does; the jolts are counted in the frame's unscaled time (the clock's +0x58).
    const double real_dt = ReadGuestF32(base, 0x827D7558);
    __imp__rex_sub_82314E58(ctx, base);
    struct Generator {
        uint32_t phases = 0;
        larecomp::camshake::ShakeClock clock;
        std::chrono::steady_clock::time_point last{};
        uint8_t value[16] = {};
    };
    static Generator generators[32];  // five shakes of three for the player's camera, with room; the camera tick's thread
    const auto now = std::chrono::steady_clock::now();
    Generator* g = &generators[0];
    for (Generator& candidate : generators) {
        if (candidate.phases == phases) {
            g = &candidate;
            break;
        }
        if (candidate.last < g->last) g = &candidate;
    }
    // A shake that starts again after not running takes its own value at once.
    if (g->phases != phases || now - g->last > std::chrono::milliseconds(100)) g->clock = {};
    g->phases = phases;
    g->last = now;
    if (larecomp::camshake::ShakeTakesNewValue(g->clock, dt, real_dt))
        std::memcpy(g->value, base + out, sizeof(g->value));
    else
        std::memcpy(base + out, g->value, sizeof(g->value));
}

// camera_shake_scale at 0 is the game's Camera Shake option off (camera_shake_core.h). The camera reads the option's flag in its update,
// sub_822B2AB0 (camera_trace.cpp wraps that one), and where it starts its shakes, sub_822B4C98.
REX_EXTERN(__imp__rex_sub_822B4C98);
extern "C" REX_FUNC(rex_sub_822B4C98) {
    const bool scaled = larecomp::settings::scale_camera_shake.Get();
    const larecomp::camshake::ShakeFlagOff off(base[ctx.r3.u32 + 89], scaled ? larecomp::settings::camera_shake_scale.Get() : 1.0);
    __imp__rex_sub_822B4C98(ctx, base);
}

// BadassBaboon's Recomp Adjustments: Continuous-time camera shake scaling
// In sub_82315000 at 0x82315188:
// The engine evaluates harmonic wave oscillations and discrete white noise from an LCG PRNG.
// This scales the shake's turning (f29 pitch, f30 roll, f31 yaw) and its movement of the camera (v126, added to the shake matrix's position
// after this) by camera_shake_scale at every frame rate; how often the shake changes is the generator's hook above.
void MCLACameraShakeFilter(PPCRegister& f31, PPCRegister& f30, PPCRegister& f29, PPCRegister& f0, const PPCRegister& r1,
                           PPCVRegister& v126) {
    if (!larecomp::settings::scale_camera_shake.Get()) return;

    const double user_scale = larecomp::settings::camera_shake_scale.Get();
    if (user_scale == 1.0) return;

    auto* base = larecomp::guest::Membase();
    if (!base) return;

    f29.f64 *= user_scale;
    f30.f64 *= user_scale;
    f31.f64 *= user_scale;
    f0.f64 = f31.f64 * f31.f64;
    larecomp::camshake::ScaleShakeOffset(v126.f32, user_scale);

    const uint32_t sp = static_cast<uint32_t>(r1.u64);
    if (sp) {
        WriteGuestF32(base, sp + 0x70, static_cast<float>(f29.f64));
        WriteGuestF32(base, sp + 0x74, static_cast<float>(f30.f64));
        WriteGuestF32(base, sp + 0x78, static_cast<float>(f31.f64));
    }
}

// BadassBaboon's Recomp Adjustments: Continuous camera transition interpolation & wrap fix
// In sub_8271F438 at 0x8271F920:
// When transitioning between camera modes (e.g. boot orbit mcTrackCS -> car chase camBoomCS,
// or driving camera -> burnout/cinematic mcCinematicCS), the engine decomposes source and destination
// matrices into Euler angles ("zxy") and interpolates yaw.
// In the original game, when (source_yaw - dest_yaw) crosses +/- pi mid-transition, the engine flips
// dest_yaw by 2*pi, causing a violent 180-degree flip in interpolated yaw (delta = 2*pi * t) and teleporting
// the camera across the car.
// Here we continuously unwrap the live relative angle delta across frames of the active transition.
// This allows both cameras to move, rotate, slew, and spin (e.g. 360-degree donuts/burnouts) dynamically,
// while mathematically guaranteeing a strictly continuous, monotonic transition arc without any
// hemisphere-flipping, stutter, or snapping.
static bool s_cam_trans_active = false;
static uint32_t s_cam_trans_obj = 0;
static uint32_t s_cam_trans_src = 0;
static uint32_t s_cam_trans_dst = 0;
static float s_cam_trans_last_t = 0.0f;
static float s_unwrapped_delta = 0.0f;
static float s_prev_raw_delta = 0.0f;

void MCLACameraTransitionSmoothing(PPCRegister& r27, PPCRegister& r26, PPCRegister& r4, const PPCRegister& r1) {
    if (!larecomp::settings::smooth_camera_transitions.Get()) return;

    auto* base = larecomp::guest::Membase();
    if (!base) return;

    const uint32_t trans_obj = static_cast<uint32_t>(r27.u64);
    const uint32_t p_t = static_cast<uint32_t>(r26.u64);
    const uint32_t p_angles = static_cast<uint32_t>(r4.u64);
    const uint32_t sp = static_cast<uint32_t>(r1.u64);

    if (!trans_obj || !p_t || !p_angles) return;

    const float t = ReadGuestF32(base, p_t);
    const uint32_t src_cam = ReadGuestU32(base, trans_obj + 192);
    const uint32_t dst_cam = ReadGuestU32(base, trans_obj + 196);

    if (!src_cam || !dst_cam) return;

    // Resolve camera matrix: if cam+156 is non-zero, matrix is at cam+80, else cam+16
    const uint32_t src_mat = (base[src_cam + 156] != 0) ? (src_cam + 80) : (src_cam + 16);
    const uint32_t dst_mat = (base[dst_cam + 156] != 0) ? (dst_cam + 80) : (dst_cam + 16);

    // Yaw in "zxy" convention is atan2(M[2][0], M[2][2]) = atan2(offset 32, offset 40)
    const float src_yaw = std::atan2(ReadGuestF32(base, src_mat + 32), ReadGuestF32(base, src_mat + 40));
    const float dst_yaw = std::atan2(ReadGuestF32(base, dst_mat + 32), ReadGuestF32(base, dst_mat + 40));

    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kTwoPi = 2.0f * kPi;

    auto normalize_angle = [kPi, kTwoPi](float a) {
        while (a > kPi)  a -= kTwoPi;
        while (a < -kPi) a += kTwoPi;
        return a;
    };

    const float raw_delta = normalize_angle(dst_yaw - src_yaw);

    const bool is_same_trans = s_cam_trans_active && (trans_obj == s_cam_trans_obj);
    const bool is_reversed = is_same_trans && (src_cam == s_cam_trans_dst) && (dst_cam == s_cam_trans_src);
    const bool is_restarted = is_same_trans && !is_reversed && (t < s_cam_trans_last_t - 0.2f);

    if (is_reversed) {
        // Native sub_8271F348 reversed this transition in-flight (e.g. user released or tapped 'A').
        // Source and destination cameras swapped, and native engine inverted t = 1.0 - t.
        // Invert our unwrapped delta so the angular path stays 100% continuous without snapping.
        s_unwrapped_delta = -s_unwrapped_delta;
        s_prev_raw_delta = raw_delta;
        s_cam_trans_src = src_cam;
        s_cam_trans_dst = dst_cam;
    } else if (!is_same_trans || is_restarted || src_cam != s_cam_trans_src || dst_cam != s_cam_trans_dst) {
        // Brand new transition starting: latch initial shortest-arc delta
        s_cam_trans_active = true;
        s_cam_trans_obj = trans_obj;
        s_cam_trans_src = src_cam;
        s_cam_trans_dst = dst_cam;
        s_unwrapped_delta = raw_delta;
        s_prev_raw_delta = raw_delta;
    } else {
        // Active transition continuing: unwrap raw_delta changes to guarantee no branch flips mid-arc
        float d_delta = normalize_angle(raw_delta - s_prev_raw_delta);
        s_unwrapped_delta += d_delta;
        s_prev_raw_delta = raw_delta;
    }

    s_cam_trans_last_t = t;

    const float t_clamped = (t < 0.0f) ? 0.0f : ((t > 1.0f) ? 1.0f : t);
    const float smooth_yaw = src_yaw + t_clamped * s_unwrapped_delta;

    // Overwrite interpolated yaw at p_angles + 4 (sp + 0x74) before sub_821B9B28 builds matrix
    WriteGuestF32(base, p_angles + 4, smooth_yaw);
    if (sp) {
        WriteGuestF32(base, sp + 0x64, smooth_yaw);
    }
}

// In sub_8271F3B0 at 0x8271F3B0:
// Transition is finished and dest_camera is activated.
// Cleanly reset transition state without hard-snapping destination camera.
void MCLACameraTransitionComplete(PPCRegister& r3) {
    s_cam_trans_active = false;
    s_cam_trans_obj = 0;
    s_cam_trans_src = 0;
    s_cam_trans_dst = 0;
    s_cam_trans_last_t = 0.0f;
    s_unwrapped_delta = 0.0f;
    s_prev_raw_delta = 0.0f;
}
// Photo mode's camera turns with the mouse's drag. sub_822B0660 is the player camera's update; in photo mode it reads the sticks one axis at a
// time through sub_822A4BB8 (right stick: inputs 67 minus 66 across, 64 minus 65 up and down), takes the dead zone off and adds value x rate x
// frame time to the camera's angles, then applies its limits and what it found the camera touching. For the frame's share of a held button's
// drag it is handed the value that makes the dragged angle (mouselook::PhotoStickValue), so all of that stays the game's. A held button gives
// no stick meanwhile (mouselook::TakeDragTurn), and a frame without drag reads the pad as before. A big turn runs the update more than once, a
// step each (mouselook::SplitPhotoTurn); the steps after the first turn only, so the zoom, the pan and the pad's sticks count once a frame.
REX_EXTERN(__imp__rex_sub_822B0660);
REX_EXTERN(__imp__rex_sub_822A4BB8);
namespace {
struct PhotoDrag {
    bool on = false;
    bool turn_only = false;    // a step after the frame's first
    float x = 0.0f, y = 0.0f;  // the values for this frame's axes, 0: the pad's own
};
thread_local PhotoDrag g_photo_drag;
}  // namespace

extern "C" REX_FUNC(rex_sub_822B0660) {
    constexpr uint32_t kFrameTime = 0x827D7558;   // the dt sub_822B0660 multiplies by
    constexpr float kYawRate = 2.0f, kPitchRate = 1.25f;  // its own, radians a second at full stick
    constexpr float kPhotoFov = 25.0f;            // the photo camera's vertical field of view before any zoom, degrees
    const PhotoDrag outer = g_photo_drag;
    g_photo_drag = {};
    larecomp::mouselook::PhotoSteps steps;
    float dt = 0.0f;
    if (PhotoSnapShotInFront(base)) {
        using Clock = std::chrono::steady_clock;
        static Clock::time_point last{};  // the camera tick's thread
        const Clock::time_point now = Clock::now();
        const float host_dt = std::chrono::duration<float>(now - last).count();
        last = now;
        float dx = 0.0f, dy = 0.0f;
        larecomp::mouselook::TakeDragTurn(host_dt, dx, dy);
        dt = ReadGuestF32(base, kFrameTime);
        mc::final_camera::Pose pose;
        double age = 0.0;
        const float fov = mc::final_camera::Latest(&pose, &age) ? pose.fov_degrees : kPhotoFov;
        const float per_count = float(larecomp::settings::cam_freelook_sens.Get()) * larecomp::mouselook::DragZoomScale(fov, kPhotoFov);
        g_photo_drag.on = true;
        steps = larecomp::mouselook::SplitPhotoTurn(dx * per_count, -dy * per_count);  // the mouse pushed away raises the camera
        g_photo_drag.x = larecomp::mouselook::PhotoStickValue(steps.yaw, kYawRate, dt);
        g_photo_drag.y = larecomp::mouselook::PhotoStickValue(steps.pitch, kPitchRate, dt);
        if ((dx != 0.0f || dy != 0.0f) && larecomp::settings::mouse_look_log.Get())
            MC_INFO("[photo-drag] counts=({:.2f}, {:.2f}) per_count={:.6f} fov={:.2f} dt={:.4f} steps={} values=({:.3f}, {:.3f})", dx, dy,
                    per_count, fov, dt, steps.count, g_photo_drag.x, g_photo_drag.y);
    }
    const uint64_t camera = ctx.r3.u64;
    for (int step = 0; step < steps.count; ++step) {
        g_photo_drag.turn_only = step != 0;
        ctx.r3.u64 = camera;
        __imp__rex_sub_822B0660(ctx, base);
    }
    g_photo_drag = outer;
}

extern "C" REX_FUNC(rex_sub_822A4BB8) {
    const uint32_t input = ctx.r4.u32;
    mc::pad_response::ReadScope response(static_cast<uint32_t>(ctx.lr));  // STEERING and TRIGGER RESPONSE: the vehicle control's reads
    __imp__rex_sub_822A4BB8(ctx, base);
    response.Done(ctx.f1.f64);
    if (!g_photo_drag.on) return;
    const bool turns = input >= 64 && input <= 67;
    const float drag = !turns ? 0.0f : input >= 66 ? g_photo_drag.x : g_photo_drag.y;
    if (g_photo_drag.turn_only && drag == 0.0f && input >= 64 && input <= 73) ctx.f1.f64 = 0.0;
    if (!turns) return;
    const bool across = input >= 66;
    const float value = across ? g_photo_drag.x : g_photo_drag.y;
    if (value == 0.0f) return;
    const bool positive = input == 67 || input == 64;
    ctx.f1.f64 = (value > 0.0f) == positive ? std::fabs(value) : 0.0f;
}

// The garage's part preview camera turns with the mouse's drag. sub_8271FAC8 is its update: it adds the right stick's push to the camera's
// angle across (+208) and up and down (+196), then wraps the first and holds the second to its limits. The frame's share of a held button's
// drag is added to the two angles before it runs, so the wrap and the limits are the game's. A held button gives no stick meanwhile
// (mouselook::TakeDragTurn); the pad and the zoom are read as before. The garage's car view and photo mode turn their own cameras.
REX_EXTERN(__imp__rex_sub_8271FAC8);
namespace larecomp::mouselook {
void MenuDragDiagOrbit(const uint8_t* base);  // menu_drag_diag.cpp
}
extern "C" REX_FUNC(rex_sub_8271FAC8) {
    constexpr uint32_t kEnabled = 227, kAcrossEnabled = 224, kUpDown = 196, kAcross = 208;
    constexpr uint32_t kWrapLow = 0x82010980, kWrapHigh = 0x82003A84;  // the two numbers it wraps +208 between
    larecomp::mouselook::MenuDragDiagOrbit(base);
    const uint32_t camera = ctx.r3.u32;
    char movie[32] = {};
    larecomp::keyboard::CurrentMovieName(movie, sizeof(movie));
    if (camera && base[camera + kEnabled] && base[camera + kAcrossEnabled] && std::strcmp(movie, "GARAGEMOVIE") == 0 &&
        !larecomp::MenuMouseGarageCamera() && !PhotoSnapShotInFront(base)) {
        using Clock = std::chrono::steady_clock;
        static Clock::time_point last{};  // the camera tick's thread
        const Clock::time_point now = Clock::now();
        const float dt = std::chrono::duration<float>(now - last).count();
        last = now;
        float dx = 0.0f, dy = 0.0f;
        larecomp::mouselook::TakeDragTurn(dt, dx, dy);
        if (dx != 0.0f || dy != 0.0f) {
            const float per_count = float(larecomp::settings::cam_freelook_sens.Get());
            const float low = ReadGuestF32(base, kWrapLow), high = ReadGuestF32(base, kWrapHigh);
            const float up_down = ReadGuestF32(base, camera + kUpDown), across = ReadGuestF32(base, camera + kAcross);
            WriteGuestF32(base, camera + kAcross, across + larecomp::mouselook::OrbitTurnUnits(dx * per_count, low, high));
            WriteGuestF32(base, camera + kUpDown, up_down + larecomp::mouselook::OrbitTurnUnits(dy * per_count, low, high));
            if (larecomp::settings::mouse_look_log.Get())
                MC_INFO("[preview-drag] counts=({:.2f}, {:.2f}) per_count={:.6f} wrap=({:.4f}, {:.4f}) across={:.4f} up_down={:.4f}", dx, dy,
                        per_count, low, high, across, up_down);
        }
    }
    __imp__rex_sub_8271FAC8(ctx, base);
}
#else // REXGLUE_HAS_XEO3_TARGET
// XEO3 stubs: empty implementations so the linker resolves codegen calls.

#include <rex/ppc/context.h>

bool Patch_DebugCamGate() { return false; }
void Patch_DebugCam(PPCRegister& r3) {}
void Patch_FOVScale(PPCRegister& f1, PPCRegister& r24) {}
void Patch_PauseShotFov(PPCRegister& f31, PPCRegister& r29) {}
void MCLACameraPosSmoothing(PPCRegister& f13) {}
void MCLACameraLookAtSmoothing(PPCRegister& f0) {}
void MCLACameraBoomFilters(PPCRegister& f13, PPCRegister& f9, PPCRegister& f1) {}
void MCLACameraBoomPosition(PPCRegister& r31, PPCRegister& f26, PPCVRegister& v0, PPCVRegister& v13, PPCVRegister& v63) {}
void MCLACameraShakeFilter(PPCRegister& f31, PPCRegister& f30, PPCRegister& f29, PPCRegister& f0, const PPCRegister& r1,
                           PPCVRegister& v126) {}
void MCLACameraTransitionSmoothing(PPCRegister& r27, PPCRegister& r26, PPCRegister& r4, const PPCRegister& r1) {}
void MCLACameraTransitionComplete(PPCRegister& r3) {}
#endif // REXGLUE_HAS_XEO3_TARGET

