#ifndef REXGLUE_HAS_XEO3_TARGET
#include "tire_offset.h"
#include "tire_camber.h"
#include "wheel_matrices.h"
#include "wheel_shift.h"

#include "mc_engine/core/logging.h"

#include <cmath>
#include <cstdint>
#include <cstring>

#include "settings/larecomp_settings.h"
#include <rex/kernel/title_runtime.h>

// ─────────────────────────────────────────────────────────────────────────
// Tire offset — the consumer for a field retail never reads.
//
// Reverse engineering (default.xex):
//
//   sub_82394388          customization reflection. TireOffset0 / TireOffset1
//                         are u8 at reflBase+2040/+2041 (reflBase = CustomData
//                         + 0x40), one per axle, immediately below RideHeight
//                         at +2042. Parsed, saved — and read by nothing. The
//                         ctor sub_82395138 zeroes the dword at 0x82395550 and
//                         hands defaults only to RideHeight and TireWidth.
//
//   sub_82354230          mcCarModel per-wheel matrix build, one pass over the
//                         four wheels. r31 = mcCarModel. Every wheel transform
//                         the renderer uses is (re)derived here each frame from
//                         the wheel/hub bone matrices (pointers at model+4192 /
//                         model+4224) times the rim/tire dimensions, so this is
//                         the last point where a shift stays purely visual and
//                         cannot accumulate: nothing here is read back into the
//                         source it was built from.
//
//   sub_8235A628          the tyre draw loop, and the proof of which block is
//                         which. At 0x8235A7B4 it loads four rows relative to
//                         `model + 1120 + 64*wheel` (-32, -16, 0, +16) into one
//                         Matrix44 and hands it to sub_8217C088 (set world) and
//                         sub_82323250 (copy into the drawable). That is the
//                         block at model+1088+64*wheel, rows at +0/16/32/48.
//
// The other blocks sub_82354230 writes (model+1344 / +1600 with stride 64,
// model+1856 / +1920 with stride 128) belong to the rest of the wheel — rim,
// brake, blur — and which is which was not traced. `tire_offset_targets` is a
// bitmask over all five so the split can be found in one run instead of one
// build per guess; bit 0 (the tyre) is the one confirmed above.
//
// Direction is taken from the matrices themselves, not from a wheel-side table:
// row0 is the axle axis, and its sign against (wheel - other wheel of the same
// axle) says whether it points outward. Mirrored wheels therefore both move
// out on a positive value without a per-side sign to get wrong.
//
// Physics is untouched: contact patches, suspension and collision keep running
// on the car the game built. Past a certain value the tyre simply intersects
// the arch (outward) or the body (inward) — geometry is the limit, and there is
// no clearance test to consult because the shipped one (sub_82392F68) only ever
// looked at radius and ride height.
// ─────────────────────────────────────────────────────────────────────────

using namespace wheel_matrices;

namespace {

constexpr uint32_t kModelVehicle    = 20;    // mcCarModel -> mcVehicle
constexpr uint32_t kVehicleCustom   = 132;   // mcVehicle -> CustomData
constexpr uint32_t kReflFromCustom  = 64;    // reflection base = CustomData+0x40
constexpr uint32_t kReflTireOffset  = 2040;  // +0 front, +1 rear

uint8_t* GetMembase() {
    auto* rt = REX_RUNTIME();
    return rt ? rt->GetMembase().GetBase() : nullptr;
}

}  // namespace

void Hook_TireOffsetWheels(PPCRegister& r31) {
    uint8_t* base = GetMembase();
    if (!base) return;

    const uint32_t model = uint32_t(r31.u64);
    if (!IsPlausibleGuestPtr(model)) return;

    const uint32_t vehicle = ReadBE32(base, model + kModelVehicle);
    if (!IsPlausibleGuestPtr(vehicle)) return;

    const uint32_t custom = ReadBE32(base, vehicle + kVehicleCustom);
    if (!IsPlausibleGuestPtr(custom)) return;

    const uint32_t refl = custom + kReflFromCustom;
    const int front = int(int8_t(base[refl + kReflTireOffset + 0]));
    const int rear = int(int8_t(base[refl + kReflTireOffset + 1]));
    const uint32_t targets = larecomp::settings::tire_offset_targets.Get();
    const float step = float(larecomp::settings::tire_offset_step.Get());
    if ((front || rear) && step > 0.0f) {
        for (int b = 0; b < kNumBlocks; ++b) {
            if (targets & (1u << b))
                ShiftBlock(base, model, kBlocks[b], front, rear, step);
        }
    }

    // Camber shares this hook. After the shift, so its pivot is the tyre where
    // it ends up.
    ApplyTireCamber(base, model, vehicle, refl, targets);
}

#else  // REXGLUE_HAS_XEO3_TARGET

#include "tire_offset.h"

void Hook_TireOffsetWheels(PPCRegister& r31) {}

#endif  // REXGLUE_HAS_XEO3_TARGET
