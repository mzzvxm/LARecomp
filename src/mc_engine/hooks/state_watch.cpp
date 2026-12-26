// Log lines for a car left in a broken state (damaged out for good, no interior, no slipstream)
// and for every repair of the player's car.
// The game reports none of what follows. Nothing here changes what it does.
#ifndef REXGLUE_HAS_XEO3_TARGET
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "hooks_internal.h"
#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "state_watch.h"

REX_EXTERN(__imp__rex_sub_82554590);  // scrThread::Abort(thread, reason)
REX_EXTERN(rex_sub_825544A0);         // the thread's script name
REX_EXTERN(__imp__rex_sub_822A7388);  // repairs a car (r3) in full
REX_EXTERN(__imp__rex_sub_82205950);  // a race menu's repair
REX_EXTERN(__imp__rex_sub_82215810);  // quickFixCar(): a race menu's repair, and joining online
REX_EXTERN(__imp__rex_sub_8265E690);  // the repair button of a race menu's repair question
REX_EXTERN(__imp__rex_sub_8265F978);  // a race results menu's repair
REX_EXTERN(__imp__rex_sub_822CADF0);  // builds the car of a slot

namespace {
constexpr uint32_t kThreadPc = 16;
mc::state_watch::Change g_damaged_out(false);  // the game thread's

// Where the call that sub_822157A0 (script repairCar()) makes to sub_822A7388 returns to.
constexpr uint32_t kRepairCarReturn = 0x822157C0;
thread_local bool g_from_race_menu = false;
thread_local bool g_from_quick_menu = false;

std::mutex g_repair_mutex;
mc::state_watch::RepairLog g_repairs;  // under g_repair_mutex
std::atomic<bool> g_repair_watched{false};

int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

bool SecondCarList(const uint8_t* base, uint32_t r13) {
    const uint32_t block = r13 ? ReadGuestU32(base, r13) : 0;
    return block != 0 && base[block + 72] != 0;
}

std::optional<float> Damage(const uint8_t* base, uint32_t car) {
    const auto damage = mc::state_watch::ReadCarDamage(
        [base](uint32_t address) { return ReadGuestU32(base, address); }, car);
    if (!damage) return std::nullopt;
    return damage->current;
}

uint32_t LocalCar(const uint8_t* base, uint32_t r13) {
    return mc::state_watch::LocalCar([base](uint32_t address) { return ReadGuestU32(base, address); },
                                     SecondCarList(base, r13));
}

void LogRepair(mc::state_watch::RepairBy by, uint32_t car, std::optional<float> before,
               std::optional<float> after) {
    std::lock_guard lock(g_repair_mutex);
    LARECOMP_APP_INFO("[repair] {}", g_repairs.Repaired(by, car, before, after, NowMs()));
    g_repair_watched = g_repairs.Watching();
}
}  // namespace

// A car that stays damaged out shows as a "began" with no "ended" after it.
void mc::state_watch::PollLocalCar(const uint8_t* base, uint32_t r13) {
    const std::optional<bool> out = LocalCarDamagedOut(
        [base](uint32_t address) { return ReadGuestU32(base, address); }, SecondCarList(base, r13));
    if (out && g_damaged_out.To(*out)) {
        LARECOMP_APP_INFO("[damage-out] {}", *out ? "began" : "ended");
    }
    if (!g_repair_watched) return;
    const uint32_t car = ::LocalCar(base, r13);
    std::lock_guard lock(g_repair_mutex);
    if (const auto line = g_repairs.Poll(car, Damage(base, car), NowMs())) LARECOMP_APP_INFO("[repair] {}", *line);
    g_repair_watched = g_repairs.Watching();
}

extern "C" REX_FUNC(rex_sub_822A7388) {
    const uint32_t car = ctx.r3.u32;
    const uint32_t local = ::LocalCar(base, ctx.r13.u32);
    if (local != 0 && car != local) {  // another driver's car
        __imp__rex_sub_822A7388(ctx, base);
        return;
    }
    const auto by = g_from_race_menu                                    ? mc::state_watch::RepairBy::kRaceMenu
                    : static_cast<uint32_t>(ctx.lr) == kRepairCarReturn ? mc::state_watch::RepairBy::kMenuScript
                                                                        : mc::state_watch::RepairBy::kGameCode;
    const std::optional<float> before = Damage(base, car);
    __imp__rex_sub_822A7388(ctx, base);
    LogRepair(by, car, before, Damage(base, car));
}

extern "C" REX_FUNC(rex_sub_82205950) {
    const bool outer = g_from_race_menu;
    g_from_race_menu = true;
    __imp__rex_sub_82205950(ctx, base);
    g_from_race_menu = outer;
}

extern "C" REX_FUNC(rex_sub_82215810) {
    const uint32_t r13 = ctx.r13.u32;
    const uint32_t car = ::LocalCar(base, r13);
    const std::optional<float> before = Damage(base, car);
    __imp__rex_sub_82215810(ctx, base);
    LogRepair(g_from_quick_menu ? mc::state_watch::RepairBy::kRaceMenuQuick
                                : mc::state_watch::RepairBy::kJoiningOnline,
              car, before, Damage(base, car));
}

extern "C" REX_FUNC(rex_sub_8265E690) {
    const bool outer = g_from_quick_menu;
    g_from_quick_menu = true;
    __imp__rex_sub_8265E690(ctx, base);
    g_from_quick_menu = outer;
}

extern "C" REX_FUNC(rex_sub_8265F978) {
    const bool outer = g_from_quick_menu;
    g_from_quick_menu = true;
    __imp__rex_sub_8265F978(ctx, base);
    g_from_quick_menu = outer;
}

// A script that hits an error is stopped for the rest of the run, and whatever it was in the middle
// of stays as it was. The game's own message goes to a print function that does nothing.
extern "C" REX_FUNC(rex_sub_82554590) {
    const uint32_t thread = ctx.r3.u32;
    const uint32_t reason = ctx.r4.u32;
    // Asking for the name runs game code: the whole context goes back, so the game's own stop
    // starts from what its caller left.
    const PPCContext saved = ctx;
    rex_sub_825544A0(ctx, base);
    const uint32_t name = ctx.r3.u32;
    ctx = saved;
    LARECOMP_APP_ERROR("[script] the game stopped script '{}' at {}: {}",
                       mc::state_watch::GuestText(base, name),
                       ReadGuestU32(base, thread + kThreadPc),
                       mc::state_watch::GuestText(base, reason));
    __imp__rex_sub_82554590(ctx, base);
}

// r4 = the slot (0 = the local player), r9 = build the car without an interior. The local player's
// car should never be built that way.
extern "C" REX_FUNC(rex_sub_822CADF0) {
    if (ctx.r4.s32 == 0 && (ctx.r9.u32 & 0xFF) != 0) {
        LARECOMP_APP_ERROR("[car] the local player's car is being built without an interior (caller {:08X})",
                           static_cast<uint32_t>(ctx.lr));
    }
    __imp__rex_sub_822CADF0(ctx, base);
}
#endif  // REXGLUE_HAS_XEO3_TARGET
