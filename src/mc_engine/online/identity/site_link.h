#pragma once
//
// "Link to larecomp.com": asks the website for a short code that registers this
// player's name on their account there, or that brings a name registered there to this
// PC. The player types the code on the site, signed in with Discord. What is sent proves
// the name (the master's ticket and a signature) or just this PC's key; the key stays here.
//

#include <string>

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

// The website as the player reads it ("larecomp.com"), and its page that takes the code.
// Both empty when the online_site setting is not a site.
std::string SiteName();
std::string SiteCodePage();

}  // namespace larecomp::identity
