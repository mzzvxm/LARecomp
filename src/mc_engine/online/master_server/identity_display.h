#pragma once

#include "../protocol/identity_protocol.h"

#include <algorithm>
#include <cstring>
#include <string>

namespace larecomp::identity {

inline std::string CleanStoredDisplay(const std::string& display) {
    std::string result;
    for (unsigned char c : display) {
        if (c < 0x20 || c == 0x7f) continue;
        if (result.size() == kNickMax) break;
        result.push_back(static_cast<char>(c));
    }
    return result;
}

inline void SetTicketNick(TicketBody& body, const std::string& display) {
    const size_t size = std::min({display.size(), kNickMax, sizeof(body.nick) - 1});
    body.nick_len = static_cast<uint8_t>(size);
    std::memset(body.nick, 0, sizeof(body.nick));
    std::memcpy(body.nick, display.data(), size);
}

}  // namespace larecomp::identity
