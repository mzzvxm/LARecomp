#pragma once

#include "../rate_my_ride/rmr_net.h"

namespace larecomp::xb {

struct Status {
    bool pending = false;
    std::string code;
    std::string gamertag;
    std::string message;
};

// F8 owns the sign-in flow. Closing the window does not interrupt approval on another device.
bool Available();
Status Update(bool enabled);
void Start();
void SignOut();

// Game workers see the account ID but never the website login or the session token.
uint64_t Xuid();
rmr::net::PostResult Post(uint64_t xuid, const char* path, const std::vector<uint8_t>& body, bool score = false);

}  // namespace larecomp::xb
