#pragma once

#include <string_view>
#include "../rate_my_ride/rmr_net.h"

namespace larecomp::xb {

// A new generation for each approval, even when relinking the same gamertag.
// The game-facing imports can identify the login without seeing its bearer.
struct Relay {
    uint64_t xuid = 0;
    std::string generation;
    std::string gamertag;
    std::string public_ip;
    uint16_t port = 0;
    std::string key;
};

Relay CurrentRelay();
rmr::net::PostResult SessionRequest(std::string_view generation, std::string_view method,
                                    std::string_view path, std::string_view body);

}  // namespace larecomp::xb
