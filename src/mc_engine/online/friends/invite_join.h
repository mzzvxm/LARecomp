// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>

namespace larecomp::friends {

// Bind the address to the invite the game is about to put up for confirmation.
// The game copies the session and six-byte machine address together. Saying no
// discards that request, leaving no override for the next session join.
class InviteJoin {
    std::atomic<uint32_t> host_{0};

 public:
    void Accept(uint32_t host) { host_.store(host); }

    void Prepare(uint8_t* request) {
        const auto* ip = request + 8;  // XSESSION_INFO.hostAddress.ina
        uint32_t host = uint32_t(ip[0]) << 24 | uint32_t(ip[1]) << 16 | uint32_t(ip[2]) << 8 | ip[3];
        if (!host || !host_.compare_exchange_strong(host, 0)) return;
        auto* address = request + 68;
        if (std::all_of(address, address + 6, [](uint8_t b) { return b == 0; }))
            std::memcpy(address, ip + 10, 6);  // abEnet
    }
};

}  // namespace larecomp::friends
