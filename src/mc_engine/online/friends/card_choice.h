#pragma once
//
// Whose GAMER CARD a number from the game opens. Only the number decides: a name that came with a Rate My Ride
// record or a leaderboard row is checked by nobody, so it never stands for the player or for anyone on a list.
//

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "../protocol/identity_protocol.h"
#include "friends.h"

namespace larecomp::friends {

enum class Who { kSelf, kFriend, kIncoming, kSent, kRecent, kBlocked, kUnknown };

// `own_ride_key` is the number the player's own Rate My Ride records carry, 0 while there is none.
inline Who FindByNumber(const View& view, uint64_t xuid, uint64_t own_ride_key, const Person*& out) {
    if (xuid == view.self.xuid || (own_ride_key && xuid == own_ride_key)) {
        out = &view.self;
        return Who::kSelf;
    }
    const std::pair<const std::vector<Person>*, Who> lists[] = {{&view.friends, Who::kFriend},
                                                               {&view.incoming, Who::kIncoming},
                                                               {&view.sent, Who::kSent},
                                                               {&view.blocked, Who::kBlocked},
                                                               {&view.recent, Who::kRecent}};
    for (const auto& [people, who] : lists)
        for (const Person& p : *people)
            if (p.xuid == xuid) {
                out = &p;
                return who;
            }
    return Who::kUnknown;
}

// Whether a name nobody checked reads like the player's own or a friend's (look-alike letters included): the
// card then warns that it may be someone else.
inline bool NameLooksKnown(const View& view, const std::string& name) {
    const std::string nick = identity::NormalizeNick(name);
    if (nick.empty()) return false;
    if (nick == identity::NormalizeNick(view.self.nick)) return true;
    for (const Person& p : view.friends)
        if (nick == identity::NormalizeNick(p.nick)) return true;
    return false;
}

}  // namespace larecomp::friends
