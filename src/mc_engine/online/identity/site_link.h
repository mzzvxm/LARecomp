#pragma once
//
// "Link to larecomp.com": asks the website for a short code that registers this
// player's name on their account there, or that brings a name registered there to this
// PC. The player types the code on the site, signed in with Discord. What is sent proves
// the name (the master's ticket and a signature) or just this PC's key; the key stays here.
//

#include <chrono>
#include <string>

#include "site_link_core.h"  // SiteLinked

namespace larecomp::identity {

enum class SiteCode { kLink, kRecover };

struct SiteLink {
    SiteCode kind = SiteCode::kLink;  // what the code, or the problem, is about
    bool working = false;
    std::string code;     // XXXX-XXXX, empty when there is none or it ran out
    int seconds_left = 0;
    std::string problem;  // why the last request gave no code
};
SiteLink GetSiteLink();

// Asks for a new code on a thread of its own; nothing while a request is under way.
void RequestSiteCode(SiteCode kind = SiteCode::kLink);

// Whether the website has this name registered with this PC's key: what it last said.
SiteLinked GetSiteLinked();
// Called all the time. Asks the website that, on a thread of its own, when SiteAskGap says it may and it is time, and
// tells the master what follows from the answer: once the name is linked, the website may move it to a new PC; once
// it is not, no more. A player who never asked for a code is never asked about.
void WatchSiteLink();

// The website as the player reads it ("larecomp.com"), and its page that takes the code.
// Both empty when the online_site setting is not a site.
std::string SiteName();
std::string SiteCodePage();

}  // namespace larecomp::identity
