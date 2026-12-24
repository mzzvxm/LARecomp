#include "achievement_test.h"

#include <cstdint>

#include <rex/kernel/function_dispatcher.h>
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/xam/achievement_manager.h>

#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "settings/larecomp_settings.h"

namespace larecomp::achievement_test {

namespace {

constexpr uint32_t kProfileRoot = 0x8288E5ACu;    // ***root, +4 = local user index
constexpr uint32_t kNetSession = 0x8286D800u;     // the object that holds the local gamers
constexpr uint32_t kLocalGamer = 0x82270170u;     // (session, user index) -> local gamer
constexpr uint32_t kQueueAchievement = 0x82274430u;  // (local gamer, achievement id)
constexpr int kFramesInGame = 1500;  // past the two looks of the catch-up (achievement_awards.cpp)

uint32_t Read32(const uint8_t* base, uint32_t address) {
    return (uint32_t(base[address]) << 24) | (uint32_t(base[address + 1]) << 16) |
           (uint32_t(base[address + 2]) << 8) | uint32_t(base[address + 3]);
}

}  // namespace

void Tick() {
    static int done = 0;
    static int frames = 0;
    const int id = larecomp::settings::mcla_test_achievement.Get();
    if (id <= 0 || id == done) return;

    const uint8_t* base = larecomp::guest::Membase();
    auto* runtime = REX_RUNTIME();
    if (!base || !runtime) return;
    uint32_t p = Read32(base, kProfileRoot);
    if (p) p = Read32(base, p);
    if (p) p = Read32(base, p);
    const uint32_t session = Read32(base, kNetSession);
    if (!p || !session) return;
    PPCFunc* local_gamer = runtime->FindFunction(kLocalGamer).value_or(nullptr);
    PPCFunc* queue = runtime->FindFunction(kQueueAchievement).value_or(nullptr);
    if (!local_gamer || !queue) return;
    const uint32_t gamer = larecomp::guest::Call<uint32_t>(local_gamer, session, Read32(base, p + 4));
    if (!gamer) {
        frames = 0;
        return;
    }
    if (++frames < kFramesInGame) return;
    done = id;
    frames = 0;

    const auto list = runtime->GetAchievementManager().ListAchievements();
    int unlocked = 0;
    uint32_t score = 0;
    for (const auto& a : list) {
        unlocked += a.unlocked ? 1 : 0;
        score += a.gamerscore;
    }
    LARECOMP_APP_INFO("[achievements] test: {} listed, {} unlocked, {}G in all", list.size(), unlocked, score);
    larecomp::guest::Call<uint32_t>(queue, gamer, static_cast<uint32_t>(id));
    LARECOMP_APP_INFO("[achievements] test: achievement {} handed to the game", id);
}

}  // namespace larecomp::achievement_test
