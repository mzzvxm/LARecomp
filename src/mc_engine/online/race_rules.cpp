// What the host of an online room allows in its races: two wheels, hydraulics, shifting for the boost.
//
// Create Match has a row for each (the game's own on/off row). The room the game opens by itself gets the defaults
// (race_rules_core.h). The rules hold for the player's own car, from the grid to the finish, and travel with the race
// options, which every player gets from the host; free roam and everything offline are as the game made them.
//
//   sub_8265A4A0  mcUIArcade, the match options: fills the list of rows (array +848, count u16 +852, capacity u16 +854)
//   sub_826583C0  puts every row back to its default
//   sub_8265DBF8  (form, event, _): 55 is the confirm button
//   sub_8226BAD0  creates the session
//   sub_82289F20  completes the options of a session nobody chose any for, before it is created
//   sub_82295BC8  (attributes, id, block): the host writes a block attribute; 18 is the race options
//   sub_8227D1B0  (to, block): a player takes the race options over
//   sub_822A0210  a player's controls to the hydraulics: +40 flags (0x8000 on, 0xFF0000 the corners), +72 the car
//   sub_823663D0  a car on two wheels: +8 the car's simulation, whose +576 bit 2 is the tournaments' own "no two wheels"
//   sub_824574C8  (user, context, value, overlapped): sets a session context. The SDK keeps them in the order they first
//                 came and a relay lists the first 24 of a room, so the rules go in ahead of the game's own
//   sub_825586E8  (engine, 0): fills the engine's torque boost
//
#include "race_rules.h"
#include "race_rules_core.h"

#ifndef REXGLUE_HAS_XEO3_TARGET

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iterator>

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "mc_engine/menus/pause_menu.h"
#include "mc_engine/online/online_common.h"
#include "mc_engine/online/online_toast.h"
#include "mc_engine/online/system_link.h"

REX_EXTERN(__imp__rex_sub_8265A4A0);
REX_EXTERN(__imp__rex_sub_826583C0);
REX_EXTERN(__imp__rex_sub_8265DBF8);
REX_EXTERN(__imp__rex_sub_8226BAD0);
REX_EXTERN(__imp__rex_sub_824574C8);
REX_EXTERN(__imp__rex_sub_82289F20);
REX_EXTERN(__imp__rex_sub_82295BC8);
REX_EXTERN(__imp__rex_sub_8227D1B0);
REX_EXTERN(__imp__rex_sub_822A0210);
REX_EXTERN(__imp__rex_sub_823663D0);
REX_EXTERN(__imp__rex_sub_825586E8);
REX_EXTERN(rex_sub_826349F0);  // (row, label key, values, wrap): makes an option row
REX_EXTERN(rex_sub_8262FFF0);  // (row, index): selects a value
REX_EXTERN(rex_sub_82130528);  // (size): the game's heap
REX_EXTERN(rex_sub_822A00C0);  // (controls, hydraulics on): builds the control map again
REX_EXTERN(rex_sub_822701C8);  // (sessions, name): the attributes of a session

namespace larecomp::race_rules {
namespace {

using Memory = rex::kernel::GuestAddressSpace;

constexpr uint32_t kCarManager = 0x82874374, kRace = 0x8286EBF8, kUiManager = 0x8286D804;
constexpr uint32_t kSessions = 0x8286D800, kSessionName = 0x8202F5BC;

// The race: the players' entries, 192 bytes each.
constexpr uint32_t kEntriesAt = 8 + 8, kEntrySize = 192, kEntryFinishAt = 32, kEntryCountAt = 8 + 3080, kEntries = 16;
constexpr uint32_t kNotFinished = 0x7FFFFFFF;

constexpr uint32_t kCarSimAt = 8, kGyroSimAt = 8;
constexpr uint32_t kSimEngineAt = 16, kSimGearboxAt = 20, kSimThrottleAt = 136, kSimSpeedAt = 224, kSimFlagsAt = 576,
                   kSimHydraulicsAt = 676, kHydraulicsFittedAt = 12;
constexpr uint32_t kGearAt = 20;
constexpr uint16_t kNoTwoWheels = 2;
constexpr uint32_t kControlFlagsAt = 40, kControlCarAt = 72;
constexpr uint32_t kHydraulicsOn = 0x8000, kHydraulicsCorners = 0xFF0000;

constexpr uint32_t kRaceOptions = 18, kConfirm = 55;
constexpr uint32_t kUiFormsAt = 48, kUiArcadeAt = 185248;
constexpr uint32_t kSearchingAt = 960, kHostingAt = 961, kCreatingAt = 962;
constexpr uint32_t kRowsAt = 848, kRowCountAt = 852, kRowRoomAt = 854;
constexpr uint32_t kRefreshSlot = 184;
constexpr uint32_t kOffOnValues = 1024;  // in the form: its list of "off" and "on"
constexpr uint32_t kRowSize = 240, kRowSelectAt = 208;

struct Row {
    const char* key;
    const char* label;
    bool Rules::* rule;
};
constexpr Row kRows[] = {
    {"RO_RxTwoWheels", "TWO WHEELS", &Rules::two_wheels},
    {"RO_RxHydraulics", "HYDRAULICS", &Rules::hydraulics},
    {"RO_RxShifting", "SHIFTING", &Rules::shifting},
};
constexpr uint32_t kRowCount = uint32_t(std::size(kRows));

// The room's rules, everything allowed until a host says otherwise. Written by the game thread, read by the cars' updates.
std::atomic<uint8_t> g_rules{7};
// What Create Match was confirmed with, until the session is made. Game thread.
bool g_chosen = false;
Rules g_choice;
uint32_t g_form = 0;              // the form the rows were made for
uint32_t g_row[kRowCount] = {};

// The player's own car. One car is stepped at a time.
BoostGate g_gate;
uint32_t g_gate_sim = 0;
bool g_stepping = false;
bool g_gated = false;

uint8_t Pack(const Rules& rules) {
    return uint8_t((rules.two_wheels ? 1 : 0) | (rules.hydraulics ? 2 : 0) | (rules.shifting ? 4 : 0));
}
Rules Current() {
    const uint8_t bits = g_rules.load(std::memory_order_relaxed);
    return {(bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0};
}

void Set(const Rules& rules, const char* from) {
    if (g_rules.exchange(Pack(rules), std::memory_order_relaxed) == Pack(rules)) return;
    LARECOMP_APP_INFO("[race-rules] {}: two wheels {}, hydraulics {}, shifting {}", from, rules.two_wheels ? "on" : "off",
                      rules.hydraulics ? "on" : "off", rules.shifting ? "on" : "off");
}

float ReadFloat(Memory* memory, uint32_t at) {
    return std::bit_cast<float>(GuestRead32(memory, at));
}

uint32_t OwnRacer(Memory* memory) {
    const uint32_t manager = GuestRead32(memory, kCarManager);
    const uint32_t racer = IsGuestPtr(manager) ? GuestRead32(memory, manager + 8) : 0;
    return IsGuestPtr(racer) ? racer : 0;
}
uint32_t OwnCar(Memory* memory) {
    const uint32_t racer = OwnRacer(memory);
    const uint32_t car = racer ? GuestRead32(memory, racer + 48) : 0;
    return IsGuestPtr(car) ? car : 0;
}
uint32_t OwnSim(Memory* memory) {
    const uint32_t car = OwnCar(memory);
    return car ? GuestRead32(memory, car + kCarSimAt) : 0;
}

// In an online race the player has a place in and has not finished.
bool Racing(Memory* memory) {
    if (!SystemLinkSessionUp()) return false;
    const uint32_t race = GuestRead32(memory, kRace);
    const uint32_t racer = OwnRacer(memory);
    if (!IsGuestPtr(race) || !racer || int32_t(GuestRead32(memory, race + kEntryCountAt)) <= 0) return false;
    for (uint32_t i = 0; i < kEntries; ++i) {
        const uint32_t entry = race + kEntriesAt + kEntrySize * i;
        if (GuestRead32(memory, entry) != racer) continue;
        const uint32_t finish = GuestRead32(memory, entry + kEntryFinishAt);
        return finish == kNotFinished || int32_t(finish) < 0;
    }
    return false;
}

// Create Match, as opposed to a search or the options of a room that is already up.
bool CreatingMatch(Memory* memory) {
    const uint32_t manager = GuestRead32(memory, kUiManager);
    const uint32_t forms = IsGuestPtr(manager) ? GuestRead32(memory, manager + kUiFormsAt) : 0;
    if (!IsGuestPtr(forms)) return false;
    const uint8_t* arcade = memory->TranslateVirtual<uint8_t*>(forms + kUiArcadeAt);
    return arcade[kHostingAt] && arcade[kCreatingAt] && !arcade[kSearchingAt];
}

uint32_t Allocate(Memory* memory, uint32_t size) {
    const uint32_t at = larecomp::guest::Call<uint32_t>(rex_sub_82130528, size);
    if (at) std::memset(memory->TranslateVirtual<uint8_t*>(at), 0, size);
    return at;
}

void ResetRows() {
    for (uint32_t i = 0; i < kRowCount; ++i)
        if (g_row[i]) larecomp::guest::Call<uint32_t>(rex_sub_8262FFF0, g_row[i], uint32_t(kDefault.*kRows[i].rule ? 1 : 0));
}

bool MakeRows(Memory* memory, uint32_t form) {
    if (g_form == form) return true;
    uint32_t made[kRowCount] = {};
    for (uint32_t i = 0; i < kRowCount; ++i) {
        PauseMenuSetGameString(kRows[i].key, kRows[i].label);
        const uint32_t length = uint32_t(std::strlen(kRows[i].key)) + 1;
        const uint32_t key = Allocate(memory, length);
        made[i] = Allocate(memory, kRowSize);
        if (!key || !made[i]) return false;
        std::memcpy(memory->TranslateVirtual<uint8_t*>(key), kRows[i].key, length);
        larecomp::guest::Call<uint32_t>(rex_sub_826349F0, made[i], key, form + kOffOnValues, 1u);
    }
    std::copy(std::begin(made), std::end(made), g_row);
    g_form = form;
    ResetRows();
    return true;
}

bool AddRows(Memory* memory, uint32_t form) {
    if (!MakeRows(memory, form)) return false;
    const uint32_t count = GuestRead16(memory, form + kRowCountAt), room = GuestRead16(memory, form + kRowRoomAt);
    uint32_t rows = GuestRead32(memory, form + kRowsAt);
    if (count + kRowCount > room) {
        const uint32_t more = count + kRowCount + 8;
        const uint32_t grown = Allocate(memory, more * 4);
        if (!grown) return false;
        for (uint32_t i = 0; i < count; ++i) GuestWrite32(memory, grown + 4 * i, GuestRead32(memory, rows + 4 * i));
        GuestWrite32(memory, form + kRowsAt, grown);
        GuestWrite16(memory, form + kRowRoomAt, uint16_t(more));
        LARECOMP_APP_INFO("[race-rules] room for {} match options (was {})", more, room);
        rows = grown;
    }
    for (uint32_t i = 0; i < kRowCount; ++i) GuestWrite32(memory, rows + 4 * (count + i), g_row[i]);
    GuestWrite16(memory, form + kRowCountAt, uint16_t(count + kRowCount));
    return true;
}

void SayNoHydraulics() {
    static std::chrono::steady_clock::time_point last;
    const auto now = std::chrono::steady_clock::now();
    if (last.time_since_epoch().count() && now - last < std::chrono::seconds(5)) return;
    last = now;
    LARECOMP_APP_INFO("[race-rules] the hydraulics are off in this race");
    OnlineToastNotice("Hydraulics are off in this race");
}

}  // namespace

void BeforeCarStep(uint32_t sim) {
    auto* memory = larecomp::guest::AddressSpace();
    if (!memory || !sim || sim != OwnSim(memory)) return;
    const bool gated = !Current().shifting && Racing(memory);
    if (!gated || !g_gated || g_gate_sim != sim) g_gate.Reset();
    g_gated = gated;
    g_gate_sim = sim;
    g_stepping = true;
    const uint32_t gearbox = GuestRead32(memory, sim + kSimGearboxAt);
    if (gated && gearbox)
        g_gate.Step(ReadFloat(memory, sim + kSimSpeedAt), ReadFloat(memory, sim + kSimThrottleAt),
                    int(GuestRead32(memory, gearbox + kGearAt)));
}

void AfterCarStep() {
    g_stepping = false;
}

Rules RoomRules() {
    return Current();
}

}  // namespace larecomp::race_rules

using namespace larecomp::race_rules;

extern "C" REX_FUNC(rex_sub_8265A4A0) {
    const uint32_t form = ctx.r3.u32;
    __imp__rex_sub_8265A4A0(ctx, base);
    auto* memory = larecomp::guest::AddressSpace();
    if (!memory || !CreatingMatch(memory) || !AddRows(memory, form)) return;
    // The list was laid out without them.
    const uint32_t refresh = GuestRead32(memory, GuestRead32(memory, form) + kRefreshSlot);
    auto* runtime = REX_RUNTIME();
    if (PPCFunc* call = runtime ? runtime->FindFunction(refresh).value_or(nullptr) : nullptr)
        larecomp::guest::Call<uint32_t>(call, form);
}

extern "C" REX_FUNC(rex_sub_826583C0) {
    const uint32_t form = ctx.r3.u32;
    __imp__rex_sub_826583C0(ctx, base);
    if (form == g_form) ResetRows();
}

extern "C" REX_FUNC(rex_sub_8265DBF8) {
    const uint32_t form = ctx.r3.u32, event = ctx.r4.u32;
    auto* memory = larecomp::guest::AddressSpace();
    if (memory && event == kConfirm && form == g_form && CreatingMatch(memory)) {
        for (uint32_t i = 0; i < kRowCount; ++i) g_choice.*kRows[i].rule = GuestRead32(memory, g_row[i] + kRowSelectAt) != 0;
        g_chosen = true;
    }
    __imp__rex_sub_8265DBF8(ctx, base);
}

extern "C" REX_FUNC(rex_sub_824574C8) {
    PPCContext rules = ctx;
    rules.r1.u32 -= 256;
    rules.r4.u64 = kRoomContext;
    rules.r5.u64 = RoomValue(g_rules.load(std::memory_order_relaxed));
    rules.r6.u64 = 0;
    __imp__rex_sub_824574C8(rules, base);
    __imp__rex_sub_824574C8(ctx, base);
}

extern "C" REX_FUNC(rex_sub_82289F20) {
    g_chosen = false;
    __imp__rex_sub_82289F20(ctx, base);
}

extern "C" REX_FUNC(rex_sub_8226BAD0) {
    Set(g_chosen ? g_choice : kDefault, g_chosen ? "a match with the host's choice" : "a room of the game's own");
    g_chosen = false;
    __imp__rex_sub_8226BAD0(ctx, base);
}

extern "C" REX_FUNC(rex_sub_82295BC8) {
    auto* memory = larecomp::guest::AddressSpace();
    if (memory && ctx.r4.u32 == kRaceOptions && ctx.r5.u32) {
        const uint32_t attributes = ctx.r3.u32, block = ctx.r5.u32;
        const uint32_t session =
            larecomp::guest::Call<uint32_t>(rex_sub_822701C8, GuestRead32(memory, kSessions), kSessionName);
        if (attributes == session) Write(memory->TranslateVirtual<uint8_t*>(block), Current());
    }
    __imp__rex_sub_82295BC8(ctx, base);
}

extern "C" REX_FUNC(rex_sub_8227D1B0) {
    auto* memory = larecomp::guest::AddressSpace();
    if (memory && ctx.r4.u32) Set(Read(memory->TranslateVirtual<uint8_t*>(ctx.r4.u32)), "the host's race options");
    __imp__rex_sub_8227D1B0(ctx, base);
}

extern "C" REX_FUNC(rex_sub_822A0210) {
    const uint32_t controls = ctx.r3.u32;
    auto* memory = larecomp::guest::AddressSpace();
    if (memory && !Current().hydraulics) {
        const uint32_t flags = GuestRead32(memory, controls + kControlFlagsAt);
        if ((flags & (kHydraulicsOn | kHydraulicsCorners)) && GuestRead32(memory, controls + kControlCarAt) == OwnCar(memory) &&
            Racing(memory)) {
            GuestWrite32(memory, controls + kControlFlagsAt, flags & ~(kHydraulicsOn | kHydraulicsCorners));
            if (flags & kHydraulicsOn) {
                larecomp::guest::Call<uint32_t>(rex_sub_822A00C0, controls, 0u);  // the sticks back to driving
                const uint32_t part = GuestRead32(memory, OwnSim(memory) + kSimHydraulicsAt);
                if (part && GuestRead32(memory, part + kHydraulicsFittedAt) >> 24) SayNoHydraulics();
            }
        }
    }
    __imp__rex_sub_822A0210(ctx, base);
}

extern "C" REX_FUNC(rex_sub_823663D0) {
    auto* memory = larecomp::guest::AddressSpace();
    const uint32_t sim = memory ? GuestRead32(memory, ctx.r3.u32 + kGyroSimAt) : 0;
    // The car's next update takes the bit away again outside the tournaments.
    if (sim && !Current().two_wheels && sim == OwnSim(memory) && Racing(memory))
        GuestWrite16(memory, sim + kSimFlagsAt, uint16_t(GuestRead16(memory, sim + kSimFlagsAt) | kNoTwoWheels));
    __imp__rex_sub_823663D0(ctx, base);
}

extern "C" REX_FUNC(rex_sub_825586E8) {
    auto* memory = larecomp::guest::AddressSpace();
    if (memory && g_gated && g_gate_sim && g_gate_sim == OwnSim(memory) &&
        GuestRead32(memory, g_gate_sim + kSimEngineAt) == ctx.r3.u32) {
        // Within the car's step the throttle tells the two refills apart; the others follow a key of the player's.
        const bool coast = g_stepping && ReadFloat(memory, g_gate_sim + kSimThrottleAt) == 0.0f;
        const uint32_t gearbox = GuestRead32(memory, g_gate_sim + kSimGearboxAt);
        const bool given = coast ? g_gate.Coast()
                                 : g_gate.GearChange(ReadFloat(memory, g_gate_sim + kSimSpeedAt),
                                                     gearbox ? int(GuestRead32(memory, gearbox + kGearAt)) : 0);
        if (!given) return;
    }
    __imp__rex_sub_825586E8(ctx, base);
}

#endif  // REXGLUE_HAS_XEO3_TARGET
