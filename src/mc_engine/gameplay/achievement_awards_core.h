#pragma once

#include <cstdint>
#include <set>
#include <vector>

namespace larecomp {

// One entry of the game's list of earned awards that names an achievement.
struct Award {
    uint32_t achievement_id = 0;
    bool delivered = false;  // the game has already told the console about it
};

// Which achievements the game's own save says are earned and the achievement file does not have: earned with a version that
// did not store them yet, or in a save brought over without its file. The game tells the console about an achievement once,
// when it is earned, so these would never arrive by themselves.
class AwardCatchUp {
public:
    // One look at the list. Returns the ids to unlock: delivered and still locked at the look before this one too, so an
    // achievement the game is writing right now is left to the game, which shows its notification.
    template <class IsUnlocked>
    std::vector<uint32_t> Look(const std::vector<Award>& awards, IsUnlocked&& is_unlocked) {
        std::set<uint32_t> waiting;
        std::vector<uint32_t> unlock;
        for (const Award& award : awards) {
            if (!award.delivered || is_unlocked(award.achievement_id)) continue;
            if (waiting_.count(award.achievement_id)) {
                unlock.push_back(award.achievement_id);
            } else {
                waiting.insert(award.achievement_id);
            }
        }
        waiting_ = std::move(waiting);
        return unlock;
    }

private:
    std::set<uint32_t> waiting_;
};

}  // namespace larecomp
