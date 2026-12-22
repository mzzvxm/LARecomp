#ifndef REXGLUE_HAS_XEO3_TARGET
#include "carbon_parts.h"
#include "larecomp_log.h"
#include "mc_engine/hooks/owned_cars.h"

#include <atomic>
#include <cstdint>
#include <cstring>

#include <string>

#include "mc_engine/hooks/hooks_internal.h"
#include "mc_engine/menus/pause_menu.h"
#include "larecomp_guest.h"
#include "settings/larecomp_settings.h"
#include <rex/kernel/function_dispatcher.h>
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

REX_EXTERN(__imp__rex_sub_82187D08);  // grmShader: pass count of the current technique
REX_EXTERN(__imp__rex_sub_82187F40);  // grmShader: begin it

// ─────────────────────────────────────────────────────────────────────────
// Extended carbon fiber parts
//
// Vanilla MCLA has exactly ONE carbon flag and it only reaches the hood.
// Reverse engineering (default.xex):
//
//   CustomData        = vehicle->[+20]->[+132]      (per-car customization)
//     +0x860 + slot   = part variant index, 55 slots (names @ off_827E9608)
//     +0x898          = CarbonFiberHood, a plain bool
//   The save reflection (sub_82394388) registers the same byte as an u8
//   named "CarbonFiberHood" at reflectionBase+2136, where
//   reflectionBase = CustomData + 0x40.
//
//   Carbon is NOT a separate model. sub_82377950 resolves the technique
//   group id of "carbonfiberhood" into dword_827E7614, and the part draw
//   loop sub_8235D500 forces it around the part being drawn:
//
//     8235DED0  cmpwi r27, 2       ; slot 2  = "hood"
//     8235DED8  cmpwi r27, 0x28    ; slot 40 = "hood_wide"
//     8235DEE4  lbz   r10, 0x898(r11)
//     8235DF00  bl    sub_82377C30 ; dword_827D5C60 = dword_827E7614
//     ...
//     8235E068  bl    sub_82377C50 ; dword_827D5C60 = -1
//
//   So the only thing keeping carbon off the trunk/roof/doors is the
//   hardcoded `slot == 2 || slot == 40` test. Widening it needs no new art
//   and no part sacrifice — the save-editing trick of stealing another
//   part's model index is working around this test, not around missing
//   geometry.
//
// What this file does:
//   * reinterprets the +0x898 byte as a BITMASK of part groups. bit0 keeps
//     its vanilla meaning (hood), so old saves and real-360 saves stay
//     valid — vanilla only ever tests the byte for non-zero.
//   * replaces the slot test in the draw loop with the mask.
//   * turns the shop's carbon button (garage action 147) from an on/off
//     toggle into a cycle through presets, so the extra groups are
//     reachable in-game without editing anything.
//   * writes every mask change into the owned car's record in the save as
//     well as into the live config, so the mask stays with that car.
//   * adds a CARBON FIBER row to the paint shop that opens a submenu of its
//     own, written into tune/ui/garage/paint.sc.xml as the game opens it.
//   * puts carbon on the stock trunk lid, which is not a part slot: it is the
//     "trunk_0" bone of the body model (see "Stock trunk lid" below).
//
// Where the byte lives per car:
//   The 0x898 byte belongs to a CarConfig (8176 bytes). Every owned car has
//   its own CarConfig in the LocalOptions save block (0x8288E920 + 1360 +
//   8176 * index; +1340 owned count, +1344 current index, +254032 dirty; past
//   30 owned cars the configs live in owned_cars.cpp's block), and
//   the game moves the WHOLE config, carbon included, both ways:
//     slot -> live   LoadOwnedVehicle sub_826A4718 -> sub_822AAE48 stages a
//                    copy, sub_822AAA18 copies it into the live config once
//                    the car has streamed in.
//     live -> slot   mcGarage::LeaveGarage sub_826AA930, FinishCheckout
//                    sub_826AA3C0, sub_826A7170, sub_8226D8F8.
//   The copy is sub_8238EE58 -> sub_823934E8, whose 64-byte block at
//   reflection +2080..+2143 covers the 55 part variants and CarbonFiberHood
//   (+2136). A mask set outside the garage would only reach the slot on the
//   next commit, so the setter writes the slot itself too.
// ─────────────────────────────────────────────────────────────────────────

// There is no cvar for the part selection on purpose. The mask is per car —
// it lives in that car's own customization data and rides along in the save,
// exactly like paint or rims — so the menus edit the car in front of you, not
// a global setting. See CarbonGetMask / CarbonSetMask at the bottom.

namespace {

// Forced technique group (grmShader) — sub_82187BE0 writes it, -1 = none.
constexpr uint32_t kForcedTechniqueGroup = 0x827D5C60;
// Technique group id of "carbonfiberhood", filled by sub_82377950 at boot.
constexpr uint32_t kCarbonGroupId = 0x827E7614;

// sub_8235D500 stack: var_5EC holds CustomData, arg_1F holds the caller's
// "carbon allowed in this pass" byte (a2).
constexpr uint32_t kSpCustomData = 0x64;
constexpr uint32_t kSpAllowCarbon = 0x66F;

constexpr uint32_t kCustomCarbonMask = 0x898;   // from CustomData
constexpr uint32_t kReflCarbonMask = 0x858;     // from CustomData + 0x40

// dword_8288DCF8 — the vehicle the local player is driving. sub_8235D500
// itself compares a1 against it to tell the hero car from traffic.
constexpr uint32_t kPlayerVehicle = 0x8288DCF8;

// LocalOptions save block (sub_82387B90 returns this static object).
constexpr uint32_t kLocalOptions = 0x8288E920;
constexpr uint32_t kLoOwnedCount = 1340;
constexpr uint32_t kLoCurrentIndex = 1344;
constexpr uint32_t kLoDirty = 254032;
// CarConfig vehicle name, char[32]. sub_8238AB50 matches owned cars by it.
constexpr uint32_t kCarConfigName = 8109;
constexpr uint32_t kCarConfigNameLen = 32;

// Part group bits. Slot indices come from off_827E9608 (55 entries).
constexpr uint8_t kGrpHood = 0x01;    // hood, hood_wide
constexpr uint8_t kGrpTrunk = 0x02;   // trunk_swap, trunk_wide
constexpr uint8_t kGrpDoors = 0x04;   // door_l/r, door_l/r_wide
constexpr uint8_t kGrpRoof = 0x08;    // conv_top, conv_topup, conv_topdown
constexpr uint8_t kGrpBumpers = 0x10; // bumper_f, bumper_r
constexpr uint8_t kGrpBody = 0x20;    // fenders, skirts, widebody
constexpr uint8_t kGrpSpoiler = 0x40; // spoiler, spoiler_b, spoiler_wide
constexpr uint8_t kGrpExtras = 0x80;  // grill, intercooler, exhaust, bike shells

// slot -> group bit. 0 means the slot never receives carbon: lights, glass,
// interior, wheels-related and occluders keep their own shaders. On a mixed
// part, materials without carbon passes keep their own technique too.
//
// The roof slots (0, 1, 22) are the exception: a soft top has no carbon
// technique, so carbon takes it off. A roofless car is a look some players
// want. Off by default, and only offered on a car with a top.
//
// The two trunk slots only hold a swapped or wide trunk. The lid a car ships
// with is part of the body model and is handled separately.
constexpr uint8_t kSlotGroup[55] = {
    /*  0 conv_top      */ kGrpRoof,
    /*  1 conv_topup    */ kGrpRoof,
    /*  2 hood          */ kGrpHood,
    /*  3 bumper_r      */ kGrpBumpers,
    /*  4 trunk_swap    */ kGrpTrunk,
    /*  5 intercooler   */ kGrpExtras,
    /*  6 bumper_f      */ kGrpBumpers,
    /*  7 fenders       */ kGrpBody,
    /*  8 skirts        */ kGrpBody,
    /*  9 spoiler       */ kGrpSpoiler,
    /* 10 spoiler_b     */ kGrpSpoiler,
    /* 11 headlight     */ 0,
    /* 12 taillight     */ 0,
    /* 13 taillight_b   */ 0,
    /* 14 frontgrill    */ kGrpExtras,
    /* 15 wheeliebar    */ 0,
    /* 16 blower        */ kGrpExtras,
    /* 17 bike_tail     */ kGrpExtras,
    /* 18 bike_tank     */ kGrpExtras,
    /* 19 bike_cowl     */ kGrpExtras,
    /* 20 door_l        */ kGrpDoors,
    /* 21 door_r        */ kGrpDoors,
    /* 22 conv_topdown  */ kGrpRoof,
    /* 23 exh_pipe      */ 0,
    /* 24 exh_side      */ 0,
    /* 25 armfl         */ 0,
    /* 26 armfr         */ 0,
    /* 27 armrl         */ 0,
    /* 28 armrr         */ 0,
    /* 29 shockfl       */ 0,
    /* 30 shockfr       */ 0,
    /* 31 shockrl       */ 0,
    /* 32 shockrr       */ 0,
    /* 33 guiderl       */ 0,
    /* 34 guiderr       */ 0,
    /* 35 axle          */ 0,
    /* 36 subbumf       */ 0,
    /* 37 subbumr       */ 0,
    /* 38 widebody      */ kGrpBody,
    /* 39 spoiler_wide  */ kGrpSpoiler,
    /* 40 hood_wide     */ kGrpHood,
    /* 41 door_l_wide   */ kGrpDoors,
    /* 42 door_r_wide   */ kGrpDoors,
    /* 43 trunk_wide    */ kGrpTrunk,
    /* 44 interior      */ 0,
    /* 45 seats_f       */ 0,
    /* 46 seats_p       */ 0,
    /* 47 door_l_int    */ 0,
    /* 48 door_r_int    */ 0,
    /* 49 stereo        */ 0,
    /* 50 stereo_l      */ 0,
    /* 51 stereo_r      */ 0,
    /* 52 steer_whl     */ 0,
    /* 53 post_gauge    */ 0,
    /* 54 occluder_     */ 0,
};

// Presets the shop button cycles through. Index 0 is "no carbon", index 1 is
// the vanilla hood-only value so a car customised here still reads correctly
// on a stock console.
constexpr uint8_t kPresets[] = {
    0x00,                                                            // off
    kGrpHood,                                                        // hood
    uint8_t(kGrpHood | kGrpTrunk),                                   // + trunk
    uint8_t(kGrpHood | kGrpTrunk | kGrpSpoiler),                     // + spoiler
    uint8_t(kGrpHood | kGrpTrunk | kGrpSpoiler | kGrpDoors),         // + doors
    uint8_t(kGrpHood | kGrpTrunk | kGrpSpoiler | kGrpDoors |
            kGrpBumpers | kGrpBody),
    uint8_t(0xFF & ~kGrpRoof),                                       // full
};
constexpr int kNumPresets = int(sizeof(kPresets) / sizeof(kPresets[0]));

constexpr const char* kPresetNames[kNumPresets] = {
    "off", "hood", "hood+trunk", "hood+trunk+spoiler",
    "+doors", "+bumpers+body", "full carbon",
};

// The live config (CustomData) is one block the player keeps across cars: the
// pointer does not change on a car swap, the game copies the next car's
// config into it. The draw loop caches its address for the menus.
std::atomic<uint32_t> g_player_custom{0};
std::atomic<uint32_t> g_player_car{0};   // model data of the player's car, for the log

uint8_t* GetMembase() {
    auto* rt = REX_RUNTIME();
    return rt ? rt->GetMembase().GetBase() : nullptr;
}

bool IsPlausibleGuestPtr(uint32_t ea) {
    return ea >= 0x1000 && ea < 0xC0000000;
}

uint32_t ReadGuestBE32(const uint8_t* base, uint32_t ea) {
    const uint8_t* p = base + ea;
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

void WriteGuestBE32(uint8_t* base, uint32_t ea, uint32_t v) {
    uint8_t* p = base + ea;
    p[0] = uint8_t((v >> 24) & 0xFF);
    p[1] = uint8_t((v >> 16) & 0xFF);
    p[2] = uint8_t((v >> 8) & 0xFF);
    p[3] = uint8_t(v & 0xFF);
}

// CarConfig +8100: non-zero when the config belongs to an owned car.
// LeaveGarage (sub_826AA930) only commits the live config to the slot when it
// is set; a showroom or test car falls through to "not owned".
constexpr uint32_t kCarConfigOwned = 8100;

// Copy bytes of the live config into the save record of the car it belongs to:
// the current owned slot, and only when that slot really holds the same car.
// Same condition LeaveGarage uses, plus the name check, because right after a
// swap the current index already points at the next car while the live config
// still holds the previous one until it streams in (sub_822AAA18).
void StoreInOwnedRecord(uint8_t* base, uint32_t custom, uint32_t offset,
                        uint32_t size) {
    if (ReadGuestBE32(base, custom + kCarConfigOwned) == 0) return;

    const int32_t count =
        static_cast<int32_t>(ReadGuestBE32(base, kLocalOptions + kLoOwnedCount));
    const int32_t index =
        static_cast<int32_t>(ReadGuestBE32(base, kLocalOptions + kLoCurrentIndex));
    if (count <= 0 || count > static_cast<int32_t>(owned_cars::Cap()) || index < 0 ||
        index >= count)
        return;

    // The slot's config: in the profile, or in the owned cars' own block.
    const uint32_t record = owned_cars::CarAddress(uint32_t(index));
    if (!record || record == custom) return;  // the live config is the record itself

    const char* live_name =
        reinterpret_cast<const char*>(base + custom + kCarConfigName);
    const char* slot_name =
        reinterpret_cast<const char*>(base + record + kCarConfigName);
    if (std::strncmp(live_name, slot_name, kCarConfigNameLen) != 0) {
        LARECOMP_APP_INFO("[Carbon] slot {} holds another car, change left in the live config",
                          index);
        return;
    }

    if (std::memcmp(base + record + offset, base + custom + offset, size) != 0) {
        std::memcpy(base + record + offset, base + custom + offset, size);
        base[kLocalOptions + kLoDirty] = 1;
    }
}

thread_local bool g_roof_pass = false;  // a roof slot is being drawn in carbon

// Shared predicate for both draw-loop sites. veh = the vehicle being drawn
// (r31 in sub_8235D500).
bool SlotWantsCarbon(uint8_t* base, uint32_t sp, int slot, uint32_t veh) {
    if (slot < 0 || slot >= int(sizeof(kSlotGroup))) return false;
    if (!base[sp + kSpAllowCarbon]) return false;  // caller's a2

    const uint32_t custom = ReadGuestBE32(base, sp + kSpCustomData);
    if (!IsPlausibleGuestPtr(custom)) return false;

    // Remember the player's live config for the menus. The byte itself is
    // left alone: the game loads it from the car's own save record.
    if (veh && veh == ReadGuestBE32(base, kPlayerVehicle)) {
        g_player_custom.store(custom, std::memory_order_relaxed);

        const uint32_t holder = ReadGuestBE32(base, veh + 20);
        const uint32_t car = holder ? ReadGuestBE32(base, holder + 80) : 0;
        if (car && g_player_car.exchange(car, std::memory_order_relaxed) != car) {
            LARECOMP_APP_INFO("[Carbon] car 0x{:08X}, mask 0x{:02X}", car,
                              base[custom + kCustomCarbonMask]);
        }
    }

    const uint8_t mask = base[custom + kCustomCarbonMask];
    if (!mask) return false;

    if (!larecomp::settings::carbon_all_parts.Get())
        return (slot == 2 || slot == 40);  // vanilla behaviour

    return (kSlotGroup[slot] & mask) != 0;
}

}  // namespace

void CustomDataStoreInOwnedRecord(uint32_t custom, uint32_t offset, uint32_t size) {
    uint8_t* base = GetMembase();
    if (base && IsPlausibleGuestPtr(custom))
        StoreInOwnedRecord(base, custom, offset, size);
}

uint8_t CarbonBitForSlot(int slot) {
    if (slot < 0 || slot >= int(sizeof(kSlotGroup))) return 0;
    return kSlotGroup[slot];
}

// ── Per-car mask ────────────────────────────────────────────────────────

bool CarbonHaveCar() {
    return g_player_custom.load(std::memory_order_relaxed) != 0 &&
           GetMembase() != nullptr;
}

uint8_t CarbonGetMask() {
    uint8_t* base = GetMembase();
    const uint32_t custom = g_player_custom.load(std::memory_order_relaxed);
    if (!base || !IsPlausibleGuestPtr(custom)) return 0;
    return base[custom + kCustomCarbonMask];
}

void CarbonSetMask(uint8_t mask) {
    uint8_t* base = GetMembase();
    const uint32_t custom = g_player_custom.load(std::memory_order_relaxed);
    const uint32_t car = g_player_car.load(std::memory_order_relaxed);
    if (!base || !IsPlausibleGuestPtr(custom)) return;

    // Live config for the renderer, owned record for the save.
    base[custom + kCustomCarbonMask] = mask;
    StoreInOwnedRecord(base, custom, kCustomCarbonMask, 1);
    LARECOMP_APP_INFO("[Carbon] mask 0x{:02X} on car 0x{:08X}", mask, car);
}

bool CarbonHasGroup(uint8_t group) {
    return (CarbonGetMask() & group) != 0;
}

void CarbonToggleGroup(uint8_t group) {
    CarbonSetMask(uint8_t(CarbonGetMask() ^ group));
}

// 0x8235DED0 — replaces `slot == 2 || slot == 40` + flag test + the call to
// sub_82377C30. Always returns true so the original block is skipped and the
// recompiled code jumps straight to 0x8235DF04. r31 = the vehicle (a1).
bool Hook_CarbonPartPush(const PPCRegister& r1, PPCRegister& r27, PPCRegister& r31) {
    uint8_t* base = GetMembase();
    if (!base) return true;

    const uint32_t sp = static_cast<uint32_t>(r1.u64);
    const int slot = static_cast<int>(static_cast<int32_t>(r27.u64));
    const uint32_t veh = static_cast<uint32_t>(r31.u64);

    if (SlotWantsCarbon(base, sp, slot, veh)) {
        const uint32_t group = ReadGuestBE32(base, kCarbonGroupId);
        WriteGuestBE32(base, kForcedTechniqueGroup, group);
        g_roof_pass = kSlotGroup[slot] == kGrpRoof;
    }
    return true;
}

// 0x8235E038 — mirror of the push site; restores the forced group to -1.
// The predicate is identical, so the push/pop pairing stays symmetric.
bool Hook_CarbonPartPop(const PPCRegister& r1, PPCRegister& r27, PPCRegister& r31) {
    uint8_t* base = GetMembase();
    if (!base) return true;

    const uint32_t sp = static_cast<uint32_t>(r1.u64);
    const int slot = static_cast<int>(static_cast<int32_t>(r27.u64));
    const uint32_t veh = static_cast<uint32_t>(r31.u64);

    if (SlotWantsCarbon(base, sp, slot, veh)) {
        WriteGuestBE32(base, kForcedTechniqueGroup, 0xFFFFFFFFu);
        g_roof_pass = false;
    }
    return true;
}

// 0x826AE248 — garage action 147. Vanilla is `flag = !flag`; with the
// extension on, walk the preset list instead. r11 = CustomData + 0x40.
bool Hook_CarbonToggle(PPCRegister& r11) {
    if (!larecomp::settings::carbon_all_parts.Get()) return false;  // let vanilla run

    uint8_t* base = GetMembase();
    if (!base) return false;

    const uint32_t refl = static_cast<uint32_t>(r11.u64);
    if (!IsPlausibleGuestPtr(refl)) return false;

    uint8_t* field = base + refl + kReflCarbonMask;
    const uint8_t cur = *field;

    int idx = 0;
    for (int i = 0; i < kNumPresets; ++i) {
        if (kPresets[i] == cur) { idx = i; break; }
    }
    const int next = (idx + 1) % kNumPresets;
    *field = kPresets[next];
    StoreInOwnedRecord(base, refl - 0x40, kCustomCarbonMask, 1);

    LARECOMP_APP_INFO("[Carbon] preset {} -> 0x{:02X} ({})", next,
                      kPresets[next], kPresetNames[next]);
    return true;  // skip the vanilla toggle
}

// ── Stock trunk lid ─────────────────────────────────────────────────────
//
// mcCarModel (sub_8235AF90) looks up the bone "trunk_0" of the body model and
// builds two bone masks: the body without it (+1040) and it alone (+1048).
// sub_8235D500 draws the body in those two halves only for cars whose tune
// flag asks for it (lbz 0xC8 at 0x8235D808), else in one call:
//
//     8235D810  cmplwi cr6, r8, 0      ; r8 = that flag
//     8235D820  bl sub_823252B8        ; body, mask +1040
//     8235D850  bl sub_823252B8        ; trunk lid, mask +1048
//
// So with trunk carbon on the flag is raised, and the second call runs with
// the carbon group forced. The lid's geometry can carry shaders without that
// technique (lamps, badges), which would draw nothing: as on other parts,
// those keep their own technique.
namespace {

constexpr uint32_t kShaderTechniqueMap = 40;  // shader +40: u8[2 * group + bucket]
constexpr int kTrunkSlot = 4;

thread_local bool g_trunk_pass = false;

// True when the forced carbon group has no technique on this shader and the
// material is to keep its own.
bool LacksCarbon(const uint8_t* base, uint32_t shader, uint32_t bucket) {
    if (g_roof_pass) return false;
    const uint32_t group = ReadGuestBE32(base, kForcedTechniqueGroup);
    if (group == 0xFFFFFFFFu || group != ReadGuestBE32(base, kCarbonGroupId)) return false;
    const uint32_t map = ReadGuestBE32(base, shader + kShaderTechniqueMap);
    const uint32_t technique = base[map + 2 * group + bucket];
    if (!technique) return true;
    // Same pass count as sub_82187D08. A mapped technique can be empty too.
    const uint32_t effect = ReadGuestBE32(base, shader + 20);
    const uint32_t passes = ReadGuestBE32(base, effect) + 16 * technique - 4;
    return !base[passes] && !base[passes + 1];
}

}  // namespace

void Hook_CarbonTrunkSplit(const PPCRegister& r1, PPCRegister& r8, PPCRegister& r31) {
    uint8_t* base = GetMembase();
    if (base && SlotWantsCarbon(base, static_cast<uint32_t>(r1.u64), kTrunkSlot,
                                static_cast<uint32_t>(r31.u64)))
        r8.u64 = 1;
}

void Hook_CarbonTrunkPush(const PPCRegister& r1, PPCRegister& r31) {
    uint8_t* base = GetMembase();
    if (!base || !SlotWantsCarbon(base, static_cast<uint32_t>(r1.u64), kTrunkSlot,
                                  static_cast<uint32_t>(r31.u64)))
        return;
    WriteGuestBE32(base, kForcedTechniqueGroup, ReadGuestBE32(base, kCarbonGroupId));
    g_trunk_pass = true;
}

void Hook_CarbonTrunkPop() {
    uint8_t* base = GetMembase();
    if (!base || !g_trunk_pass) return;
    WriteGuestBE32(base, kForcedTechniqueGroup, 0xFFFFFFFFu);
    g_trunk_pass = false;
}

extern "C" REX_FUNC(rex_sub_82187D08) {
    if (!LacksCarbon(base, ctx.r3.u32, ctx.r4.u32)) {
        __imp__rex_sub_82187D08(ctx, base);
        return;
    }
    const uint32_t forced = ReadGuestBE32(base, kForcedTechniqueGroup);
    WriteGuestBE32(base, kForcedTechniqueGroup, 0xFFFFFFFFu);
    __imp__rex_sub_82187D08(ctx, base);
    WriteGuestBE32(base, kForcedTechniqueGroup, forced);
}

extern "C" REX_FUNC(rex_sub_82187F40) {
    // r6 non-zero names the technique outright; the forced group is not used.
    if (ctx.r6.u32 != 0 || !LacksCarbon(base, ctx.r3.u32, ctx.r4.u32)) {
        __imp__rex_sub_82187F40(ctx, base);
        return;
    }
    const uint32_t forced = ReadGuestBE32(base, kForcedTechniqueGroup);
    WriteGuestBE32(base, kForcedTechniqueGroup, 0xFFFFFFFFu);
    __imp__rex_sub_82187F40(ctx, base);
    WriteGuestBE32(base, kForcedTechniqueGroup, forced);
}

// ── Paint shop submenu ──────────────────────────────────────────────────
//
// The garage menus are statecharts read from tune/ui/garage/*.sc.xml. The row
// and the submenu are declared there like the game's own (ColorPicker is the
// sibling state the paint shop already goes to and comes back from), so the
// transitions, the redraw and B are the game's.
//
// The states talk to us through garage.SetMiscColor(id), with ids the game
// does not use (taillight_color.cpp takes 22..27): 100 + 2 * row + value, and
// kRefreshId to point every row at what the car has.
namespace {

struct MenuRow {
    uint8_t bit;
    const char* state;  // the row's state; <state>Paint and <state>Carbon are its values
    const char* label;
};

// The shop still draws disabled rows. Put the only motorcycle choice first.
constexpr MenuRow kMenuRows[] = {
    {kGrpExtras,  "RxCarbonExtras",  "GRILL & INTERCOOLER"},
    {kGrpHood,    "RxCarbonHood",    "HOOD"},
    {kGrpTrunk,   "RxCarbonTrunk",   "TRUNK"},
    {kGrpDoors,   "RxCarbonDoors",   "DOORS"},
    {kGrpBumpers, "RxCarbonBumpers", "BUMPERS"},
    {kGrpBody,    "RxCarbonBody",    "FENDERS & SKIRTS"},
    {kGrpSpoiler, "RxCarbonSpoiler", "SPOILER"},
    {kGrpRoof,    "RxCarbonRoof",    "ROOF (DROPS SOFT TOP)"},
};
constexpr uint32_t kMenuRowCount = sizeof(kMenuRows) / sizeof(kMenuRows[0]);

constexpr uint32_t kFirstId = 100;
constexpr uint32_t kRefreshId = 120;
constexpr uint32_t kFindState = 0x821FA230;  // (name) -> menu state
constexpr uint32_t kStateCurrentChild = 12;

// The same model lookup as sub_8238F998, and the class test of sub_823964A8.
bool IsMotorcycle(uint8_t* base, uint32_t config) {
    constexpr uint32_t kCarTable = 0x828CD0A8;
    auto* rt = REX_RUNTIME();
    PPCFunc* lookup = rt ? rt->FindFunction(0x82396408).value_or(nullptr) : nullptr;
    const uint32_t table = ReadGuestBE32(base, kCarTable);
    if (!lookup || !table) return false;
    const uint32_t index = larecomp::guest::Call<uint32_t>(lookup, config + kCarConfigName);
    const uint32_t count = (uint32_t(base[kCarTable + 4]) << 8) | base[kCarTable + 5];
    return index < count && ReadGuestBE32(base, table + index * 104 + 24) == 3;
}

uint32_t FindState(uint32_t name) {
    auto* rt = REX_RUNTIME();
    PPCFunc* fn = rt ? rt->FindFunction(kFindState).value_or(nullptr) : nullptr;
    return fn ? larecomp::guest::Call<uint32_t>(fn, name) : 0;
}

// The garage entity's model interface is 16 bytes into mcCarModel.
// sub_8235D500 draws a top only with a part item in slot 0, 1 or 22.
bool HasSoftTop(const uint8_t* base, uint32_t entity) {
    if (!entity) return false;
    const uint32_t part = ReadGuestBE32(base, entity + 12);
    if (part < 16) return false;
    const uint32_t items = part - 16 + 6960;
    return ReadGuestBE32(base, items) || ReadGuestBE32(base, items + 4) ||
           ReadGuestBE32(base, items + 22 * 4);
}

uint8_t AvailableGroups(uint8_t* base, uint32_t config, uint32_t entity) {
    if (IsMotorcycle(base, config)) return kGrpExtras;
    return HasSoftTop(base, entity) ? 0xFF : 0xFF & ~kGrpRoof;
}

// The shop greys out disabled rows and skips them when moving the cursor.
void SetRowEnabled(uint8_t* base, uint32_t state, bool enabled) {
    constexpr uint32_t kDisabled = 0x10;
    const uint32_t flags = ReadGuestBE32(base, state + 16);
    WriteGuestBE32(base, state + 16, enabled ? flags & ~kDisabled : flags | kDisabled);
}

// Each row's current child is what it shows. Set before the rows are entered,
// the way MatchPaintTypeAndFade does it for PaintType.
void ShowMaskOnRows(uint8_t* base, uint8_t mask, uint8_t available) {
    static uint32_t names[kMenuRowCount] = {};
    auto* memory = larecomp::guest::AddressSpace();
    for (uint32_t i = 0; i < kMenuRowCount; ++i) {
        if (!names[i] && memory) {
            const size_t size = std::strlen(kMenuRows[i].state) + 1;
            names[i] = memory->SystemHeapAlloc(uint32_t(size), 0x10);
            if (names[i]) std::memcpy(base + names[i], kMenuRows[i].state, size);
        }
        if (const uint32_t state = names[i] ? FindState(names[i]) : 0) {
            SetRowEnabled(base, state, available & kMenuRows[i].bit);
            WriteGuestBE32(base, state + kStateCurrentChild, (mask & kMenuRows[i].bit) ? 1 : 0);
        }
    }
}

std::string MenuState() {
    std::string xml =
        "\n<state id=\"RxCarbonMenu\" desc=\"RxCarbonTitle\">\n"
        "<transition event=\"uinput.cancel_pressed\">\n"
        "<action expr=\"game.playSound('UI_MENU_BACK')\"></action>\n"
        "<action expr=\"goto(PartColorMenu)\"></action>\n"
        "</transition>\n"
        "<onenter expr=\"game.setPrompt(102)\"></onenter>\n"
        "<onenter expr=\"garage.SetMiscColor(" + std::to_string(kRefreshId) + ")\"></onenter>\n"
        "<data name=\"fs_template\" expr=\"42\"></data>\n";
    for (uint32_t i = 0; i < kMenuRowCount; ++i) {
        const std::string state = kMenuRows[i].state;
        xml += "<state id=\"" + state + "\" desc=\"" + state + "Label\">\n"
               "<data name=\"fs_type\" expr=\"0\"></data>\n"
               "<onenter expr=\"game.setPrompt(102)\"></onenter>\n";
        for (uint32_t value = 0; value < 2; ++value) {
            const char* suffix = value ? "Carbon" : "Paint";
            xml += "<state id=\"" + state + suffix + "\" desc=\"RxCarbonValue" + suffix + "\">\n"
                   "<onenter expr=\"garage.SetMiscColor(" + std::to_string(kFirstId + 2 * i + value) + ")\"></onenter>\n"
                   "</state>\n";
        }
        xml += "</state>\n";
    }
    return xml + "</state>\n";
}

// The row in the paint shop list: A goes to the submenu.
constexpr const char* kOpenRow =
    "\n<state id=\"RxCarbonOpen\" desc=\"RxCarbonTitle\">\n"
    "<onenter expr=\"game.setPrompt(101)\"></onenter>\n"
    "<transition event=\"uinput.right\"></transition>\n"
    "<transition event=\"uinput.lAnalogRight\"></transition>\n"
    "<transition event=\"uinput.left\"></transition>\n"
    "<transition event=\"uinput.lAnalogLeft\"></transition>\n"
    "<transition event=\"uinput.action_pressed\">\n"
    "<action expr=\"game.playSound('UI_MENU_SELECT')\"></action>\n"
    "<action expr=\"goto(RxCarbonMenu)\"></action>\n"
    "</transition>\n"
    "<data name=\"fs_type\" expr=\"0\"></data>\n"
    "</state>\n";

}  // namespace

uint8_t CarbonAvailableGroups() {
    uint8_t* base = GetMembase();
    if (!base) return 0;
    const uint32_t model = ReadGuestBE32(base, kPlayerVehicle);
    const uint32_t entity = model ? ReadGuestBE32(base, model + 20) : 0;
    const uint32_t config = entity ? ReadGuestBE32(base, entity + 132) : 0;
    return config ? AvailableGroups(base, config, entity) : 0;
}

bool AmendCarbonMenu(std::string& text) {
    // ColorPicker is PartColorMenu's next sibling: the row goes last inside
    // PartColorMenu, the submenu right after it.
    const size_t id = text.find("id=\"ColorPicker\"");
    if (id == std::string::npos) return false;
    const size_t picker = text.rfind("<state", id);
    if (picker == std::string::npos) return false;
    const size_t close = text.rfind("</state>", picker);
    if (close == std::string::npos) return false;

    // The labels must be in the string table before the menu is built.
    PauseMenuSetGameString("RxCarbonTitle", "CARBON FIBER");
    PauseMenuSetGameString("RxCarbonValuePaint", "PAINT");
    PauseMenuSetGameString("RxCarbonValueCarbon", "CARBON");
    for (const MenuRow& row : kMenuRows)
        PauseMenuSetGameString((std::string(row.state) + "Label").c_str(), row.label);

    // Back to front, so the earlier position still holds.
    text.insert(picker, MenuState());
    text.insert(close, kOpenRow);
    return true;
}

bool CarbonMenuCommand(uint8_t* base, uint32_t id, uint32_t config, uint32_t entity) {
    const bool value_id = id >= kFirstId && id < kFirstId + 2 * kMenuRowCount;
    if (!value_id && id != kRefreshId) return false;
    if (!config) return true;

    uint8_t mask = base[config + kCustomCarbonMask];
    const uint8_t available = AvailableGroups(base, config, entity);
    const bool bike = available == kGrpExtras;
    if (id == kRefreshId) {
        for (const MenuRow& row : kMenuRows) {
            const char* label = bike && row.bit == kGrpExtras ? "TAIL, TANK & COWL" : row.label;
            PauseMenuSetGameString((std::string(row.state) + "Label").c_str(), label);
        }
        ShowMaskOnRows(base, mask & available, available);
        return true;
    }
    const uint8_t bit = kMenuRows[(id - kFirstId) / 2].bit;
    if (!(available & bit)) {
        ShowMaskOnRows(base, mask & available, available);
        return true;
    }
    const uint8_t next = ((id - kFirstId) & 1) ? uint8_t(mask | bit) : uint8_t(mask & ~bit);
    if (next != mask) {
        base[config + kCustomCarbonMask] = next;
        StoreInOwnedRecord(base, config, kCustomCarbonMask, 1);
        LARECOMP_APP_INFO("[Carbon] paint shop mask 0x{:02X}", next);
    }
    return true;
}

#else  // REXGLUE_HAS_XEO3_TARGET

#include "carbon_parts.h"

bool Hook_CarbonPartPush(const PPCRegister& r1, PPCRegister& r27, PPCRegister& r31) { return false; }
bool Hook_CarbonPartPop(const PPCRegister& r1, PPCRegister& r27, PPCRegister& r31) { return false; }
bool Hook_CarbonToggle(PPCRegister& r11) { return false; }
void Hook_CarbonTrunkSplit(const PPCRegister& r1, PPCRegister& r8, PPCRegister& r31) {}
void Hook_CarbonTrunkPush(const PPCRegister& r1, PPCRegister& r31) {}
void Hook_CarbonTrunkPop() {}
bool AmendCarbonMenu(std::string&) { return false; }
bool CarbonMenuCommand(uint8_t*, uint32_t, uint32_t, uint32_t) { return false; }
void CustomDataStoreInOwnedRecord(uint32_t, uint32_t, uint32_t) {}
uint8_t CarbonBitForSlot(int slot) { return 0; }
uint8_t CarbonAvailableGroups() { return 0; }
bool CarbonHaveCar() { return false; }
uint8_t CarbonGetMask() { return 0; }
void CarbonSetMask(uint8_t mask) {}
bool CarbonHasGroup(uint8_t group) { return false; }
void CarbonToggleGroup(uint8_t group) {}

#endif  // REXGLUE_HAS_XEO3_TARGET
