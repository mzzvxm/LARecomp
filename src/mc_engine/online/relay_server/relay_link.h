// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// The link between two relays of one operator, so that friends and presence are one for the players of
// both. One relay holds the friends service (the hub). The other (the spoke) checks its own players as
// before, then passes their signed friends messages and who they are to the hub, and passes the answers
// back. No address of a player goes over the link.
//
// Every packet is encrypted and authenticated with a key both relays have. It carries its sender's time,
// which is never used twice, so that a copy sent again is dropped.
//
// No sockets and no relay types here: relay_server.cpp carries the packets.
//
//   spoke -> hub   kAlive      every 2 s
//   hub   -> spoke kAlive      the answer: without one the spoke serves friends alone
//   spoke -> hub   kMember     one connected player: who, nick, the room it is in
//   spoke -> hub   kFromPlayer a friends message as the game signed it
//   hub   -> spoke kToPlayer   a friends message for one of the spoke's players

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "../../../../thirdparty/monocypher/monocypher.h"
#include "friends_service.h"

namespace larecomp::relay_link {

constexpr uint8_t kType = 60;  // in the relay protocol's header
constexpr size_t kKeySize = 32;
constexpr size_t kMaxPlain = 1200;
constexpr int64_t kAliveEveryMs = 2000;
constexpr int64_t kDownAfterMs = 7000;       // nothing heard: the link is down
constexpr int64_t kNewSocketAfterMs = 10000;  // and after this long the spoke takes a new port
constexpr int64_t kTimeWindowMs = 120000;    // how far the two clocks may be apart
constexpr size_t kRemembered = 256;          // times seen, for packets that arrive out of order

enum class Kind : uint8_t { kAlive = 1, kMember = 2, kFromPlayer = 3, kToPlayer = 4 };
enum class Role : uint8_t { kHub = 1, kSpoke = 2 };

using Key = std::array<uint8_t, kKeySize>;

#pragma pack(push, 1)
struct Head {
    uint32_t magic;
    uint32_t version;
    uint8_t type;       // kType
    uint8_t role;       // of the sender
    uint64_t stamp_us;  // the sender's clock, always larger than in its last packet
    uint64_t boot;      // random per process
    uint8_t mac[16];
};
struct MemberHead {
    uint8_t id[friends::kIdSize];
    char nick[friends::kNickSize];
    uint32_t room;
    uint32_t host_vip;
    uint8_t room_full;
    uint8_t prop_count;
};
struct PlayerHead {
    uint8_t id[friends::kIdSize];
    uint8_t type;  // of the friends message
    uint16_t len;
};
#pragma pack(pop)

constexpr size_t kMaxProps = 40;
static_assert(sizeof(MemberHead) + kMaxProps * sizeof(browser::Prop) + 1 <= kMaxPlain);
static_assert(sizeof(PlayerHead) + friends::kBodyMax + 1 <= kMaxPlain);

inline void Nonce(const Head& h, uint8_t (&out)[24]) {
    std::memset(out, 0, sizeof(out));
    std::memcpy(out, &h.stamp_us, 8);
    std::memcpy(out + 8, &h.boot, 8);
    out[16] = h.role;
}

// One end of the link: seals what goes out, opens what comes in.
class End {
 public:
    End(const Key& key, Role role) : key_(key), role_(role) {
        std::random_device rd;
        boot_ = (static_cast<uint64_t>(rd()) << 32) ^ rd();
    }

    Role role() const { return role_; }

    // `plain` is one message: its kind, then its body. `now_us` is wall clock time.
    std::vector<uint8_t> Seal(uint32_t magic, uint32_t version, Kind kind, const void* body, size_t len,
                              uint64_t now_us) {
        std::vector<uint8_t> plain(1 + len);
        plain[0] = static_cast<uint8_t>(kind);
        if (len) std::memcpy(plain.data() + 1, body, len);
        Head h{};
        h.magic = magic;
        h.version = version;
        h.type = kType;
        h.role = static_cast<uint8_t>(role_);
        last_sent_ = std::max(last_sent_ + 1, now_us);
        h.stamp_us = last_sent_;
        h.boot = boot_;
        uint8_t nonce[24];
        Nonce(h, nonce);
        std::vector<uint8_t> out(sizeof(Head) + plain.size());
        crypto_aead_lock(out.data() + sizeof(Head), h.mac, key_.data(), nonce,
                         reinterpret_cast<const uint8_t*>(&h), offsetof(Head, mac), plain.data(), plain.size());
        std::memcpy(out.data(), &h, sizeof(h));
        return out;
    }

    // False for anything that is not a fresh packet of the other end.
    bool Open(const uint8_t* data, size_t size, uint64_t now_us, Kind& kind, std::vector<uint8_t>& body) {
        Head h{};
        if (size <= sizeof(Head) || size > sizeof(Head) + kMaxPlain) return false;
        std::memcpy(&h, data, sizeof(h));
        if (h.type != kType || h.role == static_cast<uint8_t>(role_)) return false;
        const uint64_t window = static_cast<uint64_t>(kTimeWindowMs) * 1000;
        if (h.stamp_us + window < now_us || h.stamp_us > now_us + window) return false;
        if (seen_.count({h.stamp_us, h.boot})) return false;
        if (seen_.size() >= kRemembered && h.stamp_us <= seen_.begin()->first) return false;
        uint8_t nonce[24];
        Nonce(h, nonce);
        std::vector<uint8_t> plain(size - sizeof(Head));
        if (crypto_aead_unlock(plain.data(), h.mac, key_.data(), nonce, data, offsetof(Head, mac),
                               data + sizeof(Head), plain.size()) != 0) {
            return false;
        }
        seen_.insert({h.stamp_us, h.boot});
        if (seen_.size() > kRemembered) seen_.erase(seen_.begin());
        kind = static_cast<Kind>(plain[0]);
        body.assign(plain.begin() + 1, plain.end());
        return true;
    }

 private:
    Key key_;
    Role role_;
    uint64_t boot_ = 0;
    uint64_t last_sent_ = 0;
    std::set<std::pair<uint64_t, uint64_t>> seen_;  // (stamp, boot), oldest first
};

inline std::vector<uint8_t> PackMember(const friends::Member& m) {
    MemberHead h{};
    std::memcpy(h.id, m.id.data(), friends::kIdSize);
    std::memcpy(h.nick, m.nick.data(), std::min(m.nick.size(), friends::kNickSize - 1));
    h.room = m.room;
    h.host_vip = m.host_vip;
    h.room_full = m.room_full ? 1 : 0;
    h.prop_count = static_cast<uint8_t>(std::min(m.props.size(), kMaxProps));
    std::vector<uint8_t> out(sizeof(h) + h.prop_count * sizeof(browser::Prop));
    std::memcpy(out.data(), &h, sizeof(h));
    if (h.prop_count) std::memcpy(out.data() + sizeof(h), m.props.data(), h.prop_count * sizeof(browser::Prop));
    return out;
}

inline bool UnpackMember(const std::vector<uint8_t>& body, friends::Member& m) {
    MemberHead h{};
    if (body.size() < sizeof(h)) return false;
    std::memcpy(&h, body.data(), sizeof(h));
    if (h.prop_count > kMaxProps || body.size() != sizeof(h) + h.prop_count * sizeof(browser::Prop)) return false;
    m = {};
    std::memcpy(m.id.data(), h.id, friends::kIdSize);
    m.nick.assign(h.nick, strnlen(h.nick, friends::kNickSize - 1));
    m.room = h.room;
    m.host_vip = h.host_vip;
    m.room_full = h.room_full != 0;
    m.props.resize(h.prop_count);
    if (h.prop_count) std::memcpy(m.props.data(), body.data() + sizeof(h), h.prop_count * sizeof(browser::Prop));
    return true;
}

inline std::vector<uint8_t> PackPlayer(const friends::Id& id, uint8_t type, const void* data, size_t len) {
    PlayerHead h{};
    std::memcpy(h.id, id.data(), friends::kIdSize);
    h.type = type;
    h.len = static_cast<uint16_t>(len);
    std::vector<uint8_t> out(sizeof(h) + len);
    std::memcpy(out.data(), &h, sizeof(h));
    if (len) std::memcpy(out.data() + sizeof(h), data, len);
    return out;
}

// `data` points into `body`.
inline bool UnpackPlayer(const std::vector<uint8_t>& body, friends::Id& id, uint8_t& type, const uint8_t*& data,
                         size_t& len) {
    PlayerHead h{};
    if (body.size() < sizeof(h)) return false;
    std::memcpy(&h, body.data(), sizeof(h));
    if (h.len > friends::kBodyMax || body.size() != sizeof(h) + h.len) return false;
    if (h.type < friends::kFirstType || h.type > friends::kLastType) return false;
    std::memcpy(id.data(), h.id, friends::kIdSize);
    type = h.type;
    data = body.data() + sizeof(h);
    len = h.len;
    return true;
}

}  // namespace larecomp::relay_link
