#pragma once
//
// What SYSTEM LINK and the server browser say while the server has not verified the player's name, and so does not let
// them join or host: lines of at most 36 characters. Pure, so the schedule test can check it.
//

#include <string>
#include <vector>

#include "identity_net.h"

namespace larecomp::identity {

// Empty when there is nothing to say: verified, not asked, still asking, or a server that did not answer.
inline std::vector<const char*> NameNoticeLines(Check check, const std::string& master_status, bool key_stored) {
    std::vector<const char*> out;
    const auto say = [&out](const char* first, const char* second) {
        out = {"Your online name is not verified.", "You cannot join or host yet.", first};
        if (second) out.push_back(second);
    };
    switch (check) {
        case Check::kMasterDown:
            say("The name server does not answer.", "Check your firewall or network.");
            break;
        case Check::kTaken:
            say("Someone else owns this name.", "Pick another one in My profile.");
            break;
        case Check::kClaimPending:
            say("Your name is still moving to you.", nullptr);
            break;
        case Check::kFailed:
            if (!key_stored)
                say("Close other copies of the game,", "then restart it.");
            else if (master_status == "bad_clock")
                say("Set the clock of this PC, then", "restart the game.");
            else if (master_status == "bad_nick")
                say("Pick another name in My profile.", nullptr);
            else if (master_status == "rate_limited")
                say("Too many tries from your network.", "Try again later.");
            else
                say("My profile shows why.", nullptr);
            break;
        default:
            break;
    }
    return out;
}

}  // namespace larecomp::identity
