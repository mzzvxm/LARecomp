// Vehicles: the shop's wheel-fit limits, pairwise collision, the chassis depth
// filter above 30 FPS, the Audi R8 DLC flags, and traffic (va_) cars driven as
// player cars.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include "settings/larecomp_settings.h"
#include "tire_deflection.h"
#include "axle.h"
#include "replay_check.h"
#include <mutex>
#include <rex/kernel/title_runtime.h>
#include <algorithm>
#include <cmath>
#include <cstdint>

#include "bound_node_guard.h"
#include "hooks.h"
#include "hooks_internal.h"
#include "larecomp_log.h"
#include "larecomp_guest.h"
#include "police_sound_guard.h"
#include "post_clearance.h"
#include "native_gfx/guest/guest_resources.h"

bool MCLA_ClearsPost(PPCRegister& post, PPCRegister& cached, PPCRegister& vehicle) {
    if (!larecomp::settings::post_clearance.Get()) return false;
    using namespace mcla::hooks;
    using mcla::native_gfx::IsGuestRangeReadable;
    const auto* base = larecomp::guest::Membase();
    if (!base) return false;
    const auto word = [&](uint32_t addr) { return ReadGuestU32(base, addr); };
    const auto value = [&](uint32_t addr) { return ReadGuestF32(base, addr); };
    const auto vector = [&](uint32_t addr) { return Axis{value(addr), value(addr + 4), value(addr + 8)}; };
    const auto projection = [&](uint32_t matrix) {
        return VerticalProjection{{value(matrix + 4), value(matrix + 20), value(matrix + 36)}, value(matrix + 52)};
    };

    // Limit the check to paired capsules. Other props keep their usual response.
    const uint32_t composite = word(word(post.u32 + 4) + 12);
    const uint32_t children = word(composite + 128);
    const uint32_t transforms = word(composite + 132);
    if (base[composite + 4] != 12 || (word(composite + 144) & 0xffff) != 2 ||
        !IsGuestRangeReadable(transforms, 128)) return false;
    const uint32_t outer = word(children);
    const uint32_t solid = word(children + 4);
    if (!IsGuestRangeReadable(outer, 20) || base[outer + 4] != 1 || base[solid + 4] != 1) return false;
    const float radius = value(solid + 16);
    const float height = value(solid + 20);
    if (!(radius > 0 && height >= radius && value(outer + 16) > radius)) return false;

    const uint32_t child = transforms + 64;
    const float top = projection(post.u32 + 16).CapsuleTop(vector(child + 48), vector(child + 16), radius, height);
    const uint32_t instance = word(vehicle.u32 + 28);
    const uint32_t matrix = cached.u32 ? vehicle.u32 + 272 : instance + 16;
    const uint32_t box = word(word(instance + 4) + 12);
    const float bottom = projection(matrix).BoxBottom(vector(box + 32), vector(box + 16));
    const Axis car = vector(matrix + 48);
    const Axis pole = vector(post.u32 + 64);
    const Axis toPost{pole.x - car.x, pole.y - car.y, pole.z - car.z};
    return PassesAbovePost(bottom, top, car.y, toPost, vector(matrix + 16));
}

// Mid-function hook for the places where the game looks a vehicle up again and uses
// the answer without testing it (the MCLA_SkipMissingVehicle entries in
// larecomp_config.toml). True when the pointer is zero: the game then takes that
// loop's next-car path instead of reading through a null pointer.
bool MCLA_SkipMissingVehicle(PPCRegister& vehicle) {
    return vehicle.u32 == 0;
}

// Mid-function hook in sub_826FDA48, the sound a pursuit plays from its lead police
// car. True when the car has nothing to play it from: the game then goes past the
// sound call, as its other police car sounds do. See hooks/police_sound_guard.h.
bool MCLA_SkipPoliceSoundWithoutCar(PPCRegister& instance, PPCRegister& car) {
    const auto* base = larecomp::guest::Membase();
    if (!mcla::hooks::PoliceCarHasNoSoundSource(base, instance.u32)) return false;
    static std::atomic<bool> logged{false};
    if (base && !logged.exchange(true)) {
        LARECOMP_APP_WARN("[police-sound] the pursuit's lead car has no sound source, so its sound is skipped "
                          "(car 0x{:08X}, instance 0x{:08X}, alive {}, state {}; logged once)",
                          car.u32, instance.u32, base[car.u32 + 872], ReadGuestU32(base, car.u32 + 656));
    }
    return true;
}

// Traffic (va_) vehicles turned into player cars: chassis-bound substitution.
//
// A vp_ vehicle's physics bound is a phBoundComposite (type 12) whose five children are
// the chassis phBoundGeometry plus the four wheels. A va_ vehicle's bound is a bare
// phBoundGeometry (type 4) with no composite around it -- the split is total: none of
// the 41 va_ cars has a composite, all 65 vp_/vpd_ cars do. The bound lives in the
// car's .xtl/.xtp, not the .xct.
//
// The player-vehicle code reads *(root + 0x80) as the composite's child array without
// checking the type. On a geometry, +0x80 is m_Vertices, so the first float4 of vertex
// data is used as a phBound*; the resulting garbage object reports a polygon count > 0
// with a NULL polygon array and sub_8259FF88 faults at 0x8.
//
// Substituting the root itself when it is not a composite makes the deform pass work on
// the traffic car's own 16-vertex hull. It is a no-op for every shipped player car,
// which is why it is unconditional rather than cvar-gated.
static void SubstituteChassisBound(uint32_t root, PPCRegister& child) {
    const auto* base = larecomp::guest::Membase();
    if (!base || root == 0) return;
    if (base[root + 4] != 12) child.u64 = root;
}

// 0x8232D048 in sub_8232CFF0, before `offset 0x10 from r11`. r9 holds root + 0x80.
void MCLA_TrafficChassisBound_8232D048(PPCRegister& r9, PPCRegister& r11) {
    SubstituteChassisBound(static_cast<uint32_t>(r9.u64) - 0x80u, r11);
}

// 0x8232D900 in sub_8232D8C8 (hull-index search), after word read from r11+0 into r11. r3 is
// still the root bound returned by sub_8255B9A8.
void MCLA_TrafficChassisBound_8232D900(PPCRegister& r3, PPCRegister& r11) {
    SubstituteChassisBound(static_cast<uint32_t>(r3.u64), r11);
}

// 0x8232E274 in sub_8232E238 (suspension deform), after word read from r10+0 into r31. r3 is
// still the root bound. This is the site that actually crashed.
void MCLA_TrafficChassisBound_8232E274(PPCRegister& r3, PPCRegister& r31) {
    SubstituteChassisBound(static_cast<uint32_t>(r3.u64), r31);
}

// 0x8259AA40, entry of sub_8259AA28 = phBoundComposite::ReleaseChildren, before
// halfword read from r30+0x92 into r11. mcCarSim's destructor (sub_8232CDA8) calls it on the bound
// unconditionally, and sub_8232CEB0 does the same before re-attaching one. On a
// traffic car's bare geometry, +146 lands in the middle of the quantum-offset float
// and +128 is m_Vertices, so it walks vertex data as a child pointer array. Returning
// true jumps to the epilogue at 0x8259AA90, which is exactly right: a non-composite
// has no children to release.
bool MCLA_TrafficBoundRelease_8259AA40(PPCRegister& r30) {
    const auto* base = larecomp::guest::Membase();
    const auto bound = static_cast<uint32_t>(r30.u64);
    if (!base) return false;
    return bound == 0 || base[bound + 4] != 12;
}

// A car's shader-variable cache: the object at vehicle + 1060 (its constructor is
// sub_82377808, its per-frame entry sub_823799D0 from the car update sub_823567F8).
// It holds the car shader group in two fields (+252 for the paint variables, +256 for
// the brake ones), the variable indices found in it, and two "pending" bytes (+266,
// +267) that every reader tests before it touches the group.
//
//   sub_823793E8 (+266)  binds VinylTex, DmgTex, tintColors, useGradient,
//                        materialHookups, ShadowImposterTex, shadowProjMtx
//   sub_823794E0 (+267)  binds BrakeRotorTempVal, brakeCaliperTintColor
//
// Each stores the group, then calls sub_82193AF8(group, name, 0) once per variable,
// loading the group from the object again before every call, and clears its pending
// byte last. sub_82377B88 (called by sub_82353568 when a car is set up with a new model
// handle: sub_823320C8 and sub_82335AA8) sets both pending bytes and zeroes both group
// fields. When that lands between two of those calls on the other thread, the next call
// gets a null group and sub_82193AF8's first instruction (halfword read from r3+12 into r27) reads guest
// 0xC. Seen once in 1674 logged runs (m1c-roam, 2026-11-13, guest render thread, second
// call of sub_823794E0, about 6 s after the first free-roam frame).
//
// Three small guards, no setting: a lookup in no group finds nothing; and a bind that
// ends with its group gone does not clear its pending byte, so the car binds again on
// the next update (which is what the invalidation asked for).
// CHECK: that sub_82353568 was running on the main thread at that moment (nothing in the
// log says so; the guards hold whichever thread cleared the fields).
static std::atomic<uint32_t> g_shader_bind_races{0};

static void NoteShaderBindRace(const char* where) {
    const uint32_t n = ++g_shader_bind_races;
    if (n <= 4) {
        LARECOMP_APP_WARN("[car-shader] {}: the car's shader group was cleared while it was "
                          "being bound (a car set up on another thread); binding again on "
                          "the next update ({} so far)", where, n);
    }
}

// 0x82193AF8, entry of sub_82193AF8 = look the variable `r4` up in the shader group
// `r3` (r5 = 1 makes a miss fatal); the result is an index, 0 when nothing matched.
// A null group has no variables. Returning true is a `return` with r3 = 0, the answer the
// function already gives for a miss.
bool MCLA_ShaderGroupLookup_82193AF8(PPCRegister& r3) {
    if (static_cast<uint32_t>(r3.u64) != 0) return false;
    r3.u64 = 0;
    NoteShaderBindRace("lookup");
    return true;
}

// 0x82379548 in sub_823794E0, before byte write to r31+267 that clears the brake bind's
// pending byte. r31 is the cache. True jumps to the epilogue at 0x8237954C.
bool MCLA_CarShaderBindDone_82379548(PPCRegister& r31) {
    const auto* base = larecomp::guest::Membase();
    if (!base || ReadGuestU32(base, static_cast<uint32_t>(r31.u64) + 256) != 0) return false;
    NoteShaderBindRace("brake variables");
    return true;
}

// 0x823794C8 in sub_823793E8, before byte write to r31+266 that clears the paint bind's
// pending byte. r31 is the cache. True jumps to the epilogue at 0x823794CC.
bool MCLA_CarShaderBindDone_823794C8(PPCRegister& r31) {
    const auto* base = larecomp::guest::Membase();
    if (!base || ReadGuestU32(base, static_cast<uint32_t>(r31.u64) + 252) != 0) return false;
    NoteShaderBindRace("paint variables");
    return true;
}

// The game's bound-node test sub_82574FF8(r3 = the query, r4 = a node of the bound pool, r5 = a mask): the query's box against the node's matrix (+16)
// and bound (the pointer at +4, then the box through it). Its callers (sub_8256CF78, and sub_8256CEC8, which walks the node's chain until a test says
// yes) take the node from the pool by index. A node whose bound pointer is 0 (dropped, or not filled yet) makes the first read land on guest 0xC: the
// null pointer would otherwise cause a fault during a race load.
// The guard treats such a node as empty and returns false
// (r3 = 0, then a `return`) and the callers take the next node. It fires only where the title would have died. See hooks/bound_node_guard.h.
static std::atomic<uint32_t> g_bound_node_races{0};

bool MCLA_BoundNodeTest_82574FF8(PPCRegister& r3, PPCRegister& r4) {
    if (!mcla::hooks::BoundNodeIsDropped(larecomp::guest::Membase(), static_cast<uint32_t>(r4.u64))) return false;
    r3.u64 = 0;
    const uint32_t n = ++g_bound_node_races;
    if (n <= 4) {
        LARECOMP_APP_WARN("[bound-node] the bound test was given a node with no bound (0x{:08X}), "
                          "probably one being dropped by another thread; it answers no ({} so far)",
                          static_cast<uint32_t>(r4.u64), n);
    }
    return true;
}

// Returns 'true' to inject a 'return' (return from collision function)
bool Patch_PhysicsCollision() {
    return larecomp::settings::break_pairwise_collision.Get();
}

// Ride height range. sub_82392F68 is the wheel-fit validator: with
//   f31 = TireRadius, f30 = RideHeight (negative = lowered)
// it rejects a setup when f31 + f30 < AxleToFloorboards ("ride too low
// (grinding floor)", result 1) or f31 - f30 > AxleToWheelwell ("tire too big
// (hitting wheel well)", result 2). Both AxleTo* values are per-car floats, so
// every car stops lowering at a different notch — typically -2 (rh_200), even
// though the stock table at off_820511C4/unk_820511F4 runs all the way to
// rh_800 (-0.15 m, i.e. -8) and the stepper sub_8269EED8 already clamps to
// 0..11. Zeroing f30 right after it is loaded (0x82392FF0) takes ride height
// out of both comparisons while leaving the rim/tire size checks - which only
// depend on f31 - exactly as shipped.
void Patch_RideHeightFit(PPCRegister& f30) {
    if (larecomp::settings::unlock_ride_height.Get()) f30.f64 = 0.0;
}

// Wheel sizing range. The same validator gates all four wheel mods: the shop
// writes the picked byte (rim +2046, profile +2048, width +2044, ride +2042),
// calls sub_8269EFE0, and on a bad fit puts all four bytes back - which is why a
// car refuses larger rims or fatter tires long before the stock tables run out
// (RimSize 12..28, TireProfile 0..13, TireWidth 0..16, RideHeight 0..11). The
// three comparisons in sub_82392F68 start at 0x82392FFC; jumping straight to
// the "fits" tail at 0x823930FC reports success for every combination, so the
// menus expose their full stock lists. Cosmetic only - no geometry is created,
// the tires just clip the arches at the extremes.
bool Patch_WheelFitBypass() {
    return larecomp::settings::unlock_wheel_fit.Get();
}

void Patch_BypassVehicleDLC(PPCRegister& r30) {
    auto* base = larecomp::guest::Membase();
    if (!base) return;

    uint32_t struct_addr = static_cast<uint32_t>(r30.u64);
    if (struct_addr == 0) return;

    uint8_t* ptr = base + struct_addr;

    // Preço em offset 0x2C, big-endian
    uint32_t price = (uint32_t(ptr[0x2C]) << 24) | (uint32_t(ptr[0x2D]) << 16) |
                     (uint32_t(ptr[0x2E]) << 8)  | uint32_t(ptr[0x2F]);

    if (price == 118000) {
        LARECOMP_APP_INFO("[Audi R8] Restaurando ContentFlags/PortalRewardIdx para valores padrão");

        // ContentDownloadFlags (0x30) = 1, ContentFlags (0x34) = 1 — big-endian
        ptr[0x30] = 0; ptr[0x31] = 0; ptr[0x32] = 0; ptr[0x33] = 1;
        ptr[0x34] = 0; ptr[0x35] = 0; ptr[0x36] = 0; ptr[0x37] = 1;
        // PortalRewardIdx (0x38) = -1 (0xFFFFFFFF)
        ptr[0x38] = 0xFF; ptr[0x39] = 0xFF; ptr[0x3A] = 0xFF; ptr[0x3B] = 0xFF;
    }
}

// BadassBaboon's Recomp Adjustments: Vehicle chassis suspension damping & ground depth filter continuous-time scaling
// 0x82563720: upper half assignment from flt_82001D14@ha into r11 in sub_82563298.
// f0 is the chassis ground depth filter coefficient alpha (0.10 at 30 FPS, 0.05 at 60 FPS).
void MCLAChassisDepthSmoothing(PPCRegister& f0) {
    if (!larecomp::settings::smooth_chassis_depth.Get()) return;

    auto* base = larecomp::guest::Membase();
    if (!base) return;

    const float dt = ReadGuestF32(base, kGuestFrameDelta);
    if (dt > 0.0f && dt <= 0.25f) {
        f0.f64 = 1.0 - std::pow(0.90, static_cast<double>(dt) * 30.0);
    }
}

// BadassBaboon's Recomp Adjustments: Suspension ground pushback damper velocity authority expansion
// 0x8256384C: before call to sub_825A3D90 in sub_82563298.
// f0 holds the true unclamped penetration velocity (x - x_prev) / dt.
// f3 holds the velocity clamped to [-2.5, +2.5] by the original code.
// Clamping to 2.5 m/s clips damping authority during high-G compression/rebound (sharp turns, burnouts),
// starving the critically-damped PD solver of velocity damping and causing limit-cycle hopping.
void MCLAChassisGroundPushbackDamper(PPCRegister& f0, PPCRegister& f3) {
    if (!larecomp::settings::smooth_chassis_depth.Get()) return;

    const float unclamped_v = static_cast<float>(f0.f64);
    f3.f64 = std::clamp(unclamped_v, -12.0f, 12.0f);
}

// BadassBaboon's Recomp Adjustments: Suspension ground pushback acceleration limiter and high-FPS impulse scaling
// 0x82563850: entry after call to sub_825A3D90 in sub_82563298.
// f1 is the acceleration returned by sub_825A3D90.
// Limiting excessive pushback acceleration prevents single-frame spring spikes from kicking the chassis upward.
// At > 60 FPS (e.g. 100, 120, 144, 240+ FPS uncapped), sub_82563298 executes 1/dt times per second instead of 60.
// Scaling by min(1.0f, dt * 60.0f) ensures that the cumulative pushback impulse per second matches the 60 Hz reference
// and prevents suspension over-stiffening or hopping at high frame rates.
void MCLAChassisPushbackAccel(PPCRegister& f1) {
    if (!larecomp::settings::smooth_chassis_depth.Get()) return;

    auto* base = larecomp::guest::Membase();
    float dt_scale = 1.0f;
    if (base) {
        const float dt = ReadGuestF32(base, kGuestFrameDelta);
        if (dt > 0.0f && dt < (1.0f / 60.0f)) {
            dt_scale = dt * 60.0f;
        }
    }

    const float clamped_a = std::clamp(static_cast<float>(f1.f64), -100.0f, 120.0f);
    f1.f64 = static_cast<double>(clamped_a * dt_scale);
}

namespace {
std::mutex axleLock;
mc::axle::Table axles;

void ForgetDrive(uint32_t drive) {
    std::lock_guard lock(axleLock);
    axles.Forget(drive);
}
}  // namespace

void MCLAAxleStep(PPCRegister& drive, PPCRegister& result, PPCRegister& old, PPCRegister& change,
                  PPCRegister& omega, PPCRegister& slope, PPCRegister& low) {
    const auto* base = larecomp::guest::Membase();
    const auto car = ReadGuestU32(base, drive.u32 + 8);
    if (!car || ReadGuestU32(base, car + 404) != drive.u32 || ReadGuestU32(base, drive.u32 + 16)) return;
    const auto bits = ReadGuestU32(base, kGuestFrameDelta);
    std::lock_guard lock(axleLock);
    if (!mc::replay_check::CorrectedHandling()) {
        axles.Forget(drive.u32);
        return;
    }
    axles.Apply(drive.u32, car, mc::axle::g_updates.load(), bits, result.f64, old.f64,
                change.f64, omega.f64, slope.f64, low.f64);
}

void MCLAAxleWarp(PPCRegister& racer) {
    const auto* base = larecomp::guest::Membase();
    const auto entity = ReadGuestU32(base, racer.u32 + 48);
    const auto car = entity ? ReadGuestU32(base, entity + 8) : 0;
    if (car) ForgetDrive(ReadGuestU32(base, car + 404));
}

void MCLAAxleInit(PPCRegister& drive) { ForgetDrive(drive.u32); }
void MCLAAxleReset(PPCRegister& drive) { ForgetDrive(drive.u32); }
void MCLAAxleLow(PPCRegister& drive) { ForgetDrive(drive.u32); }
void MCLAAxleDestroy(PPCRegister& drive) { ForgetDrive(drive.u32); }

// Only the static branch above optimum slip supplies a remaining distance.
void MCLATireDeflection(PPCRegister& sticking, PPCRegister& remaining, PPCRegister& travel, PPCRegister& dt) {
    if (sticking.u32 != 1 || dt.u64 >= std::bit_cast<uint64_t>(1.0 / 60.0 - 1e-7)) return;
    if (mc::replay_check::CorrectedHandling() && mc::ReachesSlidingLimit(remaining.f64, travel.f64, dt.f64))
        sticking.u64 = 0;
}

// Motorcycle gyro: mcBikeGyro::Update (sub_823688B8, slot 2 of the vtable at
// 0x820488C0). It runs only for bikes; cars use mcCarGyro::Update, which already
// steps with dt. Each call lerps a smoothed position and a smoothed velocity by
// a fixed factor that the game only knows for two rates: k below 60 FPS, k/2 at
// 60 and above. At 120 or 144 FPS the 60 FPS factor is applied two to almost
// five times as often and the bike settles that much faster. The <60 value is
// the 30 FPS console tuning; stepping it in continuous time,
//   k(dt) = 1 - (1 - k30)^(30 dt),
// gives exactly k30 at 30 FPS and the same response at any other rate.
static void StepBikeGyroFilter(PPCRegister& factor, double k30) {
    if (!larecomp::settings::smooth_bike_gyro.Get()) return;

    auto* base = larecomp::guest::Membase();
    if (!base) return;

    const float dt = ReadGuestF32(base, kGuestFrameDelta);
    if (dt > 0.0f && dt <= 0.25f) {
        factor.f64 = 1.0 - std::pow(1.0 - k30, static_cast<double>(dt) * 30.0);
    }
}

// 0x8236895C: smoothed position, 0.40 x 2.0 = 0.80 at 30 FPS.
void MCLABikeGyroPositionFilter(PPCRegister& f13) { StepBikeGyroFilter(f13, 0.80); }

// 0x823689F0: smoothed velocity, 0.15 x 2.0 = 0.30 at 30 FPS.
void MCLABikeGyroVelocityFilter(PPCRegister& f0) { StepBikeGyroFilter(f0, 0.30); }

// BadassBaboon's Recomp Adjustments: Lateral tire grip & slip velocity continuous-time smoothing
// 0x82369E40: loc_82369E40 in sub_823688B8.
// f0 is the tire slip filter coefficient alpha (0.30 at < 60 FPS, 0.15 at >= 60 FPS).
void MCLATireSlipSmoothing(PPCRegister& f0) {
    if (!larecomp::settings::smooth_vehicle_physics.Get()) return;

    auto* base = larecomp::guest::Membase();
    if (!base) return;

    const float dt = ReadGuestF32(base, kGuestFrameDelta);
    if (dt > 0.0f && dt <= 0.25f) {
        // Console reference: retention at 30 FPS = (1.0 - 0.30) = 0.70 per step.
        f0.f64 = 1.0 - std::pow(0.70, static_cast<double>(dt) * 30.0);
    }
}
#else // REXGLUE_HAS_XEO3_TARGET
// XEO3 stubs: empty implementations so the linker resolves codegen calls.

#include <rex/ppc/context.h>

bool Patch_PhysicsCollision() { return false; }
bool MCLA_ClearsPost(PPCRegister&, PPCRegister&, PPCRegister&) { return false; }
bool MCLA_SkipMissingVehicle(PPCRegister&) { return false; }
bool MCLA_SkipPoliceSoundWithoutCar(PPCRegister&, PPCRegister&) { return false; }
void Patch_RideHeightFit(PPCRegister& f30) {}
bool Patch_WheelFitBypass() { return false; }
void Patch_BypassVehicleDLC(PPCRegister& r30) {}
void MCLAChassisDepthSmoothing(PPCRegister& f0) {}
void MCLAChassisGroundPushbackDamper(PPCRegister& f0, PPCRegister& f3) {}
void MCLAChassisPushbackAccel(PPCRegister& f1) {}
void MCLABikeGyroPositionFilter(PPCRegister& f13) {}
void MCLABikeGyroVelocityFilter(PPCRegister& f0) {}
void MCLAAxleStep(PPCRegister&, PPCRegister&, PPCRegister&, PPCRegister&, PPCRegister&, PPCRegister&, PPCRegister&) {}
void MCLAAxleReset(PPCRegister&) {}
void MCLAAxleLow(PPCRegister&) {}
void MCLAAxleInit(PPCRegister&) {}
void MCLAAxleWarp(PPCRegister&) {}
void MCLAAxleDestroy(PPCRegister&) {}
void MCLATireDeflection(PPCRegister&, PPCRegister&, PPCRegister&, PPCRegister&) {}
void MCLATireSlipSmoothing(PPCRegister& f0) {}
void MCLA_TrafficChassisBound_8232D048(PPCRegister& r9, PPCRegister& r11) {}
void MCLA_TrafficChassisBound_8232D900(PPCRegister& r3, PPCRegister& r11) {}
void MCLA_TrafficChassisBound_8232E274(PPCRegister& r3, PPCRegister& r31) {}
bool MCLA_TrafficBoundRelease_8259AA40(PPCRegister& r30) { return false; }
bool MCLA_ShaderGroupLookup_82193AF8(PPCRegister& r3) { return false; }
bool MCLA_CarShaderBindDone_82379548(PPCRegister& r31) { return false; }
bool MCLA_CarShaderBindDone_823794C8(PPCRegister& r31) { return false; }
bool MCLA_BoundNodeTest_82574FF8(PPCRegister& r3, PPCRegister& r4) { return false; }
#endif // REXGLUE_HAS_XEO3_TARGET
