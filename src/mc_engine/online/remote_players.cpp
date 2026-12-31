#ifndef REXGLUE_HAS_XEO3_TARGET
//
// The gamer manager (138004 bytes, vtable 0x8202FE54) has 31 slots of 220 bytes at +131152, the local gamer's first:
//   +20   u8, 4 while the slot's car traffic is up
//   +196  the player; their gamertag is at +92 of it, char[16], and their online address, the relay's, at +20
//   +212  the 22304-byte item with the cars that go back and forth; the description being received is at +8280
// sub_82277D20 updates all of them, r3 = the manager. The cars other players send are read inside it.
//
#include "remote_players.h"

#include <atomic>
#include <mutex>
#include <utility>

#include <rex/ppc/context.h>

#include "larecomp_guest.h"
#include "online_common.h"

REX_EXTERN(__imp__rex_sub_82277D20);

namespace larecomp::online {
namespace {

constexpr uint32_t kSlots = 131152;
constexpr uint32_t kSlotSize = 220;
constexpr uint32_t kSlotCount = 31;
constexpr uint32_t kSlotState = 20;
constexpr uint8_t kSlotUp = 4;
constexpr uint32_t kSlotPlayer = 196;
constexpr uint32_t kSlotItem = 212;
constexpr uint32_t kPlayerTag = 92;
constexpr uint32_t kPlayerAddress = 20;
constexpr uint32_t kTagMax = 16;
constexpr uint32_t kItemDescription = 8280;

std::atomic<int> g_players{0};
thread_local uint32_t t_manager = 0;

struct Listed {
    std::mutex mutex;
    std::vector<RemotePlayer> players;
};
Listed& TheList() {
    static Listed* list = new Listed();  // the game's threads may outlive the statics
    return *list;
}

}  // namespace

int RemotePlayers() { return g_players.load(std::memory_order_relaxed); }

std::vector<RemotePlayer> RemoteList() {
    std::lock_guard<std::mutex> lock(TheList().mutex);
    return TheList().players;
}

std::string PlayerOfCar(uint32_t description) {
    auto* memory = larecomp::guest::AddressSpace();
    if (!memory || !IsGuestPtr(t_manager)) return {};
    for (uint32_t i = 0; i < kSlotCount; ++i) {
        const uint32_t slot = t_manager + kSlots + i * kSlotSize;
        const uint32_t item = GuestRead32(memory, slot + kSlotItem);
        if (!IsGuestPtr(item) || item + kItemDescription != description) continue;
        const uint32_t player = GuestRead32(memory, slot + kSlotPlayer);
        return IsGuestPtr(player) ? GuestCStr(memory, player + kPlayerTag, kTagMax) : std::string();
    }
    return {};
}

}  // namespace larecomp::online

extern "C" REX_FUNC(rex_sub_82277D20) {
    using namespace larecomp::online;
    const uint32_t manager = ctx.r3.u32;
    const uint32_t outer = t_manager;
    t_manager = manager;
    __imp__rex_sub_82277D20(ctx, base);
    t_manager = outer;
    auto* memory = larecomp::guest::AddressSpace();
    if (!memory || !IsGuestPtr(manager)) return;
    int players = 0;
    std::vector<RemotePlayer> list;
    for (uint32_t i = 0; i < kSlotCount; ++i) {
        const uint32_t slot = manager + kSlots + i * kSlotSize;
        const uint32_t player = GuestRead32(memory, slot + kSlotPlayer);
        if (*memory->TranslateVirtual<const uint8_t*>(slot + kSlotState) != kSlotUp || !IsGuestPtr(player)) continue;
        ++players;
        list.push_back({GuestRead32(memory, player + kPlayerAddress), GuestCStr(memory, player + kPlayerTag, kTagMax)});
    }
    g_players.store(players, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(TheList().mutex);
    TheList().players.swap(list);
}

#endif  // REXGLUE_HAS_XEO3_TARGET
