#pragma once
//
// One request from the game to the website: the name's code (site_link.cpp) and the
// friend list (friends/friends.cpp). Blocks; called on a thread of its own.
//

#include <cstddef>
#include <string>

#include "site_link_core.h"

namespace larecomp::identity {

struct SiteReply {
    long status = 0;  // 0: no answer
    std::string body;
    std::string why;  // for the log
};

SiteReply PostToSite(const SiteAddress& site, const std::string& path, const std::string& body, size_t most_answer);

// The online_site setting; false when it is not a site.
bool ConfiguredSite(SiteAddress& out);

}  // namespace larecomp::identity
