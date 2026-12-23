#pragma once
//
// "Link to larecomp.com": asks the website for a short code that registers this
// player's name on their account there. The player types the code on the site. What is
// sent proves the name (the master's ticket and a signature); the key stays here.
//

#include <string>

namespace larecomp::identity {

struct SiteLink {
    bool working = false;
    std::string code;     // XXXX-XXXX, empty when there is none or it ran out
    int seconds_left = 0;
    std::string problem;  // why the last request gave no code
};
SiteLink GetSiteLink();

// Asks for a new code on a thread of its own; nothing while a request is under way.
void RequestSiteCode();

// The website as the player reads it ("larecomp.com"), and its page that takes the code.
// Both empty when the online_site setting is not a site.
std::string SiteName();
std::string SiteCodePage();

}  // namespace larecomp::identity
