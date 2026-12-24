#include "achievement_awards.h"

#include <cstdint>
#include <vector>

#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>
#include <rex/xam/achievement_manager.h>

#include "achievement_awards_core.h"
#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "settings/larecomp_settings.h"

REX_EXTERN(__imp__rex_sub_822D16E0);  // per-frame update of the object with the list of earned awards

namespace larecomp::achievement_awards {

namespace {

// The object: a list of 16 byte entries {key, ..., +8 state} from +52 to +56, and a hash table of the awards that name an
// achievement (buckets at +1624, their count at +1628; a node is {key, achievement id, avatar award, next}).
constexpr uint32_t kListBegin = 52;
constexpr uint32_t kListEnd = 56;
constexpr uint32_t kBuckets = 1624;
constexpr uint32_t kBucketCount = 1628;  // u16
constexpr uint32_t kEntrySize = 16;
constexpr uint32_t kEntryState = 8;      // bits 2..4
constexpr int kDelivered = 5;
constexpr uint32_t kMostEntries = 4096;
constexpr int kCallsBetweenLooks = 600;

uint32_t Read32(const uint8_t* base, uint32_t address) {
    return (uint32_t(base[address]) << 24) | (uint32_t(base[address + 1]) << 16) |
           (uint32_t(base[address + 2]) << 8) | uint32_t(base[address + 3]);
}

std::vector<Award> ReadAwards(const uint8_t* base, uint32_t object, uint32_t* entries) {
    std::vector<Award> awards;
    const uint32_t begin = Read32(base, object + kListBegin);
    const uint32_t end = Read32(base, object + kListEnd);
    const uint32_t buckets = Read32(base, object + kBuckets);
    const uint32_t bucket_count = Read32(base, object + kBucketCount) >> 16;
    *entries = 0;
    if (!buckets || !bucket_count || !begin || end < begin || (end - begin) / kEntrySize > kMostEntries) return awards;
    *entries = (end - begin) / kEntrySize;
    for (uint32_t entry = begin; entry < end; entry += kEntrySize) {
        const uint32_t key = Read32(base, entry);
        if ((key >> 24) != 'a') continue;
        uint32_t node = Read32(base, buckets + 4 * (key % bucket_count));
        for (uint32_t steps = 0; node && steps < kMostEntries; ++steps, node = Read32(base, node + 12)) {
            if (Read32(base, node) != key) continue;
            const uint32_t id = Read32(base, node + 4);
            if (static_cast<int32_t>(id) >= 0) {
                awards.push_back({id, ((base[entry + kEntryState] >> 2) & 7) == kDelivered});
            }
            break;
        }
    }
    return awards;
}

}  // namespace

void Update(uint32_t object) {
    static int calls = 0;
    static AwardCatchUp catch_up;
    if (++calls < kCallsBetweenLooks) return;
    calls = 0;
    const uint8_t* base = larecomp::guest::Membase();
    auto* runtime = REX_RUNTIME();
    if (!base || !runtime || !object) return;

    uint32_t entries = 0;
    const std::vector<Award> awards = ReadAwards(base, object, &entries);
    auto& manager = runtime->GetAchievementManager();
    if (larecomp::settings::mcla_test_achievement.Get() > 0) {
        for (const Award& award : awards) {
            LARECOMP_APP_INFO("[achievements] award: achievement {} delivered {} unlocked {}", award.achievement_id,
                              award.delivered ? 1 : 0, manager.IsUnlocked(award.achievement_id) ? 1 : 0);
        }
        LARECOMP_APP_INFO("[achievements] awards: {} entries, {} name an achievement", entries, awards.size());
    }
    for (uint32_t id : catch_up.Look(awards, [&](uint32_t id) { return manager.IsUnlocked(id); })) {
        // Without a notification: a long save would show one for each of them, one after another.
        if (manager.UnlockAchievement(id, rex::xam::AchievementNotification::kSuppress) ==
            rex::xam::AchievementUnlockResult::kUnlocked) {
            LARECOMP_APP_INFO("[achievements] achievement {} restored from the save", id);
        }
    }
}

}  // namespace larecomp::achievement_awards

// The game's per-frame update of the object that holds its list of earned awards.
extern "C" REX_FUNC(rex_sub_822D16E0) {
    larecomp::achievement_awards::Update(ctx.r3.u32);
    __imp__rex_sub_822D16E0(ctx, base);
}
