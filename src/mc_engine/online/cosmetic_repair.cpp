// SPDX-License-Identifier: GPL-3.0-only
#include "cosmetic_repair.h"

#include <bit>
#include <cstdint>

#include <rex/kernel/function_dispatcher.h>
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "mc_engine/online/online_common.h"
#include "mc_engine/online/online_toast.h"
#include "mc_engine/sdk_access.h"

namespace larecomp::cosmetic_repair {
namespace {

constexpr uint32_t kCarManager = 0x82874374;
constexpr uint32_t kHasCar = 0x821E80F8;           // (manager, slot) -> bool
constexpr uint32_t kGetCar = 0x822A3998;           // (manager, slot) -> car
constexpr uint32_t kRepairParts = 0x8233E1B0;      // (parts): doors, hood and bumpers back in place
constexpr uint32_t kInOnlineSession = 0x82387A18;  // () -> bool
constexpr uint32_t kNetGame = 0x8286D800;          // +4296 = what sends the game's messages
constexpr uint32_t kSendFullRepair = 0x8227AC68;   // (sender): the others repair their copy of this car in full
constexpr uint32_t kSendDamage = 0x8227C8F0;       // (sender, damage message, direction)
constexpr uint32_t kPlaySound = 0x821E6800;        // (name)
constexpr uint32_t kQuickFixSound = 0x8201CC74;    // "QUICK_FIX_MASTER"
constexpr uint32_t kGuestMalloc = 0x82130528;

// The six parts the game marks as broken off.
constexpr uint32_t kBrokenParts[] = {1672, 1720, 1768, 1816, 1864, 1912};

// Bits of the car simulation's +592: damaged out, wrecked.
constexpr uint32_t kWreckedBits = 0x4 | 0x10;

template <typename... Args>
uint32_t CallAt(uint32_t address, Args... args) {
    auto* runtime = REX_RUNTIME();
    PPCFunc* fn = runtime ? runtime->FindFunction(address).value_or(nullptr) : nullptr;
    return fn ? larecomp::guest::Call<uint32_t>(fn, args...) : 0;
}

// Tells the other players. The game's repair message also clears the damage of their copy of the car,
// so its damage message follows with the value the car really has: no hit, the same total.
void TellOthers(rex::kernel::GuestAddressSpace* mem, uint32_t damage) {
    if (!(CallAt(kInOnlineSession, 0u) & 0xFF)) return;
    const uint32_t net = GuestRead32(mem, kNetGame);
    const uint32_t sender = IsGuestPtr(net) ? GuestRead32(mem, net + 4296) : 0;
    if (!IsGuestPtr(sender)) return;

    static uint32_t block = 0;  // one for the run, 16-byte aligned: the message (24 bytes), then the direction
    if (!block) {
        const uint32_t made = CallAt(kGuestMalloc, 64u);
        if (!made) return;
        block = (made + 15) & ~15u;
    }
    for (uint32_t at = 0; at < 48; at += 4) GuestWrite32(mem, block + at, 0);
    GuestWrite32(mem, block + 4, GuestRead32(mem, damage + 40));
    GuestWrite32(mem, block + 32 + 8, std::bit_cast<uint32_t>(1.0f));

    CallAt(kSendFullRepair, sender);
    CallAt(kSendDamage, sender, block, block + 32);
}

}  // namespace

void RepairLocalCar() {
    auto* mem = larecomp::guest::AddressSpace();
    const uint32_t manager = mem ? GuestRead32(mem, kCarManager) : 0;
    if (!IsGuestPtr(manager) || !(CallAt(kHasCar, manager, 0u) & 0xFF)) return;
    const uint32_t car = CallAt(kGetCar, manager, 0u);
    const uint32_t instance = IsGuestPtr(car) ? GuestRead32(mem, car + 48) : 0;
    if (!IsGuestPtr(instance)) return;

    const uint32_t simulation = GuestRead32(mem, instance + 8);
    const uint32_t body = GuestRead32(mem, instance + 12);
    const uint32_t damage = GuestRead32(mem, instance + 20);
    const uint32_t parts = GuestRead32(mem, instance + 84);
    const uint32_t broken = GuestRead32(mem, instance + 132);
    if (!IsGuestPtr(simulation) || !IsGuestPtr(body) || !IsGuestPtr(damage) || !IsGuestPtr(parts) ||
        !IsGuestPtr(broken))
        return;

    const float value = std::bit_cast<float>(GuestRead32(mem, damage + 36));
    if (GuestRead32(mem, simulation + 592) & kWreckedBits) {
        LARECOMP_APP_INFO("[repair] looks: not while the car is wrecked (damage {:.1f})", value);
        OnlineToastNotice("You can't repair a wrecked car.");
        return;
    }

    // What the game's own full repair (sub_822A7388) does to the looks, without its damage reset and its nitro refill.
    for (const uint32_t part : kBrokenParts) GuestWrite8(mem, broken + part, 0);
    CallAt(kRepairParts, parts);
    const uint32_t body_type = GuestRead32(mem, body);
    if (IsGuestPtr(body_type)) CallAt(GuestRead32(mem, body_type + 4), body);

    CallAt(kPlaySound, kQuickFixSound);
    TellOthers(mem, damage);
    OnlineToastNotice("Bodywork repaired. Damage and nitro stay the same.");
    LARECOMP_APP_INFO("[repair] looks: done, damage {:.1f} before and {:.1f} after", value,
                      std::bit_cast<float>(GuestRead32(mem, damage + 36)));
}

}  // namespace larecomp::cosmetic_repair
