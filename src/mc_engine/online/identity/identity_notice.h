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
            say("The name server does not answer.", nullptr);
            out.push_back("It may be down, or a firewall");
            out.push_back("may be blocking it.");
            break;
        case Check::kTaken:
            say("Someone else owns this name.", "Pick another one in My profile.");
            break;
        case Check::kClaimPending:
            say("Your name is still moving to you.", nullptr);
            break;
        case Check::kFailed:
            if (!key_stored)
                say("The game could not save its key.", "Close other copies and restart.");
            else if (master_status == "bad_clock")
                say("Set the clock of this PC, then", "press Check again in My profile.");
            else if (master_status == "bad_nick")
                say("Pick another name in My profile.", nullptr);
            else if (master_status == "rate_limited")
                say("Too many requests for names.", "Try again later.");
            else
                say("My profile shows why.", nullptr);
            break;
        default:
            break;
    }
    return out;
}

}  // namespace larecomp::identity
