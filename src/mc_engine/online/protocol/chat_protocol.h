// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// Lobby text chat over the relay: wire format and delivery rules, shared by the
// game (chat/chat.cpp) and the relay (relay_server.cpp). No SDK, no platform
// headers.
//
// The SDK carries message types 50..59 between the game and the relay without
// looking at them (rex/xam/title_channel.h). The relay already knows who sent
// each datagram (its address is proven by the ping) and which players trade
// game data with it (the room), so it names the sender itself and forwards the
// line to the room, the sender included.
//
//   game  -> relay  kChatSend        {seq, len, text}
//   relay -> game   kChatSendAck     {seq}
//   relay -> game   kChatDeliver     {id, name, len, text}
//   game  -> relay  kChatDeliverAck  {id}
//
// Both directions are stop-and-wait: one line is in flight per player, resent
// until acknowledged. That keeps the order, and makes "same number as the last
// one" enough to drop a duplicate. A line the relay refuses for being too fast
// is NOT acknowledged, so the resend delivers it once the budget refills.
//

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace larecomp::chat {

constexpr uint8_t kChatSend = 50;
constexpr uint8_t kChatSendAck = 51;
constexpr uint8_t kChatDeliver = 52;
constexpr uint8_t kChatDeliverAck = 53;

constexpr size_t kTextMax = 240;  // bytes of UTF-8
constexpr size_t kNameMax = 15;   // bytes of the gamertag

#pragma pack(push, 1)
// Bodies, after the protocol's MsgHeader. All little-endian; `len` bytes of text
// follow SendBody and DeliverBody.
struct SendBody {
    uint32_t seq;
    uint16_t len;
};
struct AckBody {
    uint32_t id;
};
struct DeliverBody {
    uint32_t id;
    char name[kNameMax + 1];  // NUL padded
    uint16_t len;
};
#pragma pack(pop)

// Well formed UTF-8 (no overlong forms, no surrogates) without control
// characters, the C1 block and the bidirectional overrides included.
inline bool ValidUtf8(std::string_view s) {
    size_t i = 0;
    while (i < s.size()) {
        const uint8_t c = static_cast<uint8_t>(s[i]);
        uint32_t cp = 0;
        size_t n = 0;
        uint32_t min = 0;
        if (c < 0x80) {
            cp = c, n = 1;
        } else if ((c & 0xE0) == 0xC0) {
            cp = c & 0x1Fu, n = 2, min = 0x80;
        } else if ((c & 0xF0) == 0xE0) {
            cp = c & 0x0Fu, n = 3, min = 0x800;
        } else if ((c & 0xF8) == 0xF0) {
            cp = c & 0x07u, n = 4, min = 0x10000;
        } else {
            return false;
        }
        if (i + n > s.size()) return false;
        for (size_t k = 1; k < n; ++k) {
            const uint8_t t = static_cast<uint8_t>(s[i + k]);
            if ((t & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (t & 0x3Fu);
        }
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        if (cp < 0x20 || (cp >= 0x7F && cp <= 0x9F)) return false;
        if ((cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x2069)) return false;
        i += n;
    }
    return true;
}

inline bool ValidText(std::string_view s) {
    return !s.empty() && s.size() <= kTextMax && s.find_first_not_of(' ') != std::string_view::npos && ValidUtf8(s);
}

inline bool ValidName(std::string_view s) {
    return !s.empty() && s.size() <= kNameMax && ValidUtf8(s);
}

}  // namespace larecomp::chat
