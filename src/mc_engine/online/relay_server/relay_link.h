// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// The link between two relays of one operator, so that friends and presence are one for the players of
// both. One relay holds the friends service (the hub). The other (the spoke) checks its own players as
// before, then passes their signed friends messages and who they are to the hub, and passes the answers
// back. No address of a player goes over the link.
//
// Every packet is encrypted and authenticated with a key both relays have. It carries its sender's time,
// which is never used twice, so that a copy sent again is dropped, and the number of the run of the relay it
// is for, so that packets meant for an earlier run are not taken as news.
//
// The hub does not take the spoke's word for who a player is: the player's ticket from the nick server comes
// with it. Players without one are names for the recent players of their room and nothing else.
//
// No sockets and no relay types here: relay_server.cpp carries the packets.
//
//   spoke -> hub   kAlive      every 2 s, with the nick server key the spoke checks players with
//   hub   -> spoke kAlive      the answer: without one the spoke serves friends alone
//   spoke -> hub   kMember     one connected player: who, nick, the room it is in
//   spoke -> hub   kFromPlayer a friends message as the game signed it
//   hub   -> spoke kToPlayer   a friends message for one of the spoke's players

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "../../../../thirdparty/monocypher/monocypher.h"
#include "../protocol/identity_protocol.h"
#include "friends_service.h"

namespace larecomp::relay_link {

constexpr uint8_t kType = 60;  // in the relay protocol's header
constexpr uint8_t kLinkVersion = 1;  // of what follows it; relays of two versions do not link
constexpr size_t kKeySize = 32;
constexpr size_t kMaxPlain = 1200;
constexpr int64_t kAliveEveryMs = 2000;
constexpr int64_t kDownAfterMs = 7000;       // nothing heard: the link is down
constexpr int64_t kNewSocketAfterMs = 10000;  // and after this long the spoke takes a new port
constexpr int64_t kTimeWindowMs = 120000;    // how far the two clocks may be apart
constexpr size_t kRemembered = 256;          // times seen per run, for packets that arrive out of order
constexpr size_t kRememberedRuns = 16;
constexpr uint64_t kClockStepUs = 5000000;   // our clock went back by more than this: start a new run
constexpr size_t kMaxLinkPlayers = 1024;     // of the spoke, held by the hub
constexpr int kPacketsPerSecond = 1000;      // the hub takes from the spoke, keepalives aside
constexpr int kMessagesPerPlayer = 20;       // friends messages a second, as for a local player
constexpr int kGuestPacketsPerSecond = 200;  // guest names, apart from the players' packets
constexpr int kGuestsPerRoom = 16;           // passed on at a time
constexpr int64_t kGuestsEveryMs = 5000;     // and no more often than this for one room

enum class Kind : uint8_t { kAlive = 1, kMember = 2, kFromPlayer = 3, kToPlayer = 4 };
enum class Role : uint8_t { kHub = 1, kSpoke = 2 };

using Key = std::array<uint8_t, kKeySize>;

#pragma pack(push, 1)
struct Head {
    uint32_t magic;
    uint32_t version;
    uint8_t type;       // kType
    uint8_t link;       // kLinkVersion
    uint8_t role;       // of the sender
    uint64_t stamp_us;  // the sender's clock, larger than in its last packet unless the run is new
    uint64_t boot;      // random per run of the sender
    uint64_t echo;      // the receiver's boot as the sender last heard it, 0 = not yet
    uint8_t mac[16];
};
struct MemberHead {
    uint8_t id[friends::kIdSize];
    char nick[friends::kNickSize];
    uint32_t room;
    uint32_t host_vip;
    uint8_t room_full;
    uint8_t guest;  // no proven name; else the player's ticket follows
    uint8_t prop_count;
};
struct PlayerHead {
    uint8_t id[friends::kIdSize];
    uint8_t type;  // of the friends message
    uint16_t len;
};
#pragma pack(pop)

constexpr size_t kMaxProps = 40;
static_assert(sizeof(MemberHead) + sizeof(identity::Ticket) + kMaxProps * sizeof(browser::Prop) + 1 <= kMaxPlain);
static_assert(sizeof(PlayerHead) + friends::kBodyMax + 1 <= kMaxPlain);

inline void Nonce(const Head& h, uint8_t (&out)[24]) {
    std::memset(out, 0, sizeof(out));
    std::memcpy(out, &h.stamp_us, 8);
    std::memcpy(out + 8, &h.boot, 8);
    out[16] = h.role;
}

// What an opened packet says about the run that sent it.
struct From {
    uint64_t boot = 0;     // the sender's
    bool current = false;  // it answers this run of ours
};

// True for a packet of a relay whose link has another version. Nothing else in it can be read.
inline bool OtherVersion(const uint8_t* data, size_t size) {
    return size >= sizeof(Head) && data[offsetof(Head, link)] != kLinkVersion;
}

// One end of the link: seals what goes out, opens what comes in.
class End {
 public:
    End(const Key& key, Role role) : key_(key), role_(role) { NewRun(); }

    Role role() const { return role_; }
    uint64_t boot() const { return boot_; }

    // `plain` is one message: its kind, then its body. `now_us` is wall clock time, `echo` the other end's
    // boot as last heard.
    std::vector<uint8_t> Seal(uint32_t magic, uint32_t version, Kind kind, const void* body, size_t len,
                              uint64_t now_us, uint64_t echo) {
        std::vector<uint8_t> plain(1 + len);
        plain[0] = static_cast<uint8_t>(kind);
        if (len) std::memcpy(plain.data() + 1, body, len);
        // After the clock is set back the times would stay ahead of it, and the other end would refuse them.
        if (last_sent_ > now_us + kClockStepUs) NewRun();
        Head h{};
        h.magic = magic;
        h.version = version;
        h.type = kType;
        h.link = kLinkVersion;
        h.role = static_cast<uint8_t>(role_);
        last_sent_ = std::max(last_sent_ + 1, now_us);
        h.stamp_us = last_sent_;
        h.boot = boot_;
        h.echo = echo;
        uint8_t nonce[24];
        Nonce(h, nonce);
        std::vector<uint8_t> out(sizeof(Head) + plain.size());
        crypto_aead_lock(out.data() + sizeof(Head), h.mac, key_.data(), nonce,
                         reinterpret_cast<const uint8_t*>(&h), offsetof(Head, mac), plain.data(), plain.size());
        std::memcpy(out.data(), &h, sizeof(h));
        return out;
    }

    // False for anything that is not a fresh packet of the other end.
    bool Open(const uint8_t* data, size_t size, uint64_t now_us, Kind& kind, std::vector<uint8_t>& body,
              From& from) {
        Head h{};
        if (size <= sizeof(Head) || size > sizeof(Head) + kMaxPlain) return false;
        std::memcpy(&h, data, sizeof(h));
        if (h.type != kType || h.link != kLinkVersion || h.role == static_cast<uint8_t>(role_)) return false;
        const uint64_t window = static_cast<uint64_t>(kTimeWindowMs) * 1000;
        if (h.stamp_us + window < now_us || h.stamp_us > now_us + window) return false;
        const auto run = seen_.find(h.boot);
        if (run != seen_.end()) {
            const std::set<uint64_t>& stamps = run->second;
            if (stamps.count(h.stamp_us)) return false;
            if (stamps.size() >= kRemembered && h.stamp_us < *stamps.begin()) return false;
        }
        uint8_t nonce[24];
        Nonce(h, nonce);
        std::vector<uint8_t> plain(size - sizeof(Head));
        if (crypto_aead_unlock(plain.data(), h.mac, key_.data(), nonce, data, offsetof(Head, mac),
                               data + sizeof(Head), plain.size()) != 0) {
            return false;
        }
        Remember(h.boot, h.stamp_us, now_us);
        kind = static_cast<Kind>(plain[0]);
        body.assign(plain.begin() + 1, plain.end());
        from = {h.boot, h.echo == boot_};
        return true;
    }

 private:
    void NewRun() {
        std::random_device rd;
        boot_ = (static_cast<uint64_t>(rd()) << 32) ^ rd();
        last_sent_ = 0;
    }

    void Remember(uint64_t boot, uint64_t stamp_us, uint64_t now_us) {
        const uint64_t window = static_cast<uint64_t>(kTimeWindowMs) * 1000;
        // A run whose newest packet is too old to be accepted needs no memory.
        for (auto it = seen_.begin(); it != seen_.end();)
            it = *it->second.rbegin() + window < now_us ? seen_.erase(it) : std::next(it);
        if (seen_.size() >= kRememberedRuns && !seen_.count(boot)) {
            auto oldest = seen_.begin();
            for (auto it = seen_.begin(); it != seen_.end(); ++it)
                if (*it->second.rbegin() < *oldest->second.rbegin()) oldest = it;
            seen_.erase(oldest);
        }
        std::set<uint64_t>& stamps = seen_[boot];
        stamps.insert(stamp_us);
        if (stamps.size() > kRemembered) stamps.erase(stamps.begin());
    }

    Key key_;
    Role role_;
    uint64_t boot_ = 0;
    uint64_t last_sent_ = 0;
    std::map<uint64_t, std::set<uint64_t>> seen_;  // run -> the times taken from it
};

// `ticket` for a player with a proven name, null for one without.
inline std::vector<uint8_t> PackMember(const friends::Member& m, const identity::Ticket* ticket) {
    MemberHead h{};
    std::memcpy(h.id, m.id.data(), friends::kIdSize);
    std::memcpy(h.nick, m.nick.data(), std::min(m.nick.size(), friends::kNickSize - 1));
    h.room = m.room;
    h.host_vip = m.host_vip;
    h.room_full = m.room_full ? 1 : 0;
    h.guest = ticket ? 0 : 1;
    h.prop_count = static_cast<uint8_t>(std::min(m.props.size(), kMaxProps));
    const size_t proof = ticket ? sizeof(identity::Ticket) : 0;
    std::vector<uint8_t> out(sizeof(h) + proof + h.prop_count * sizeof(browser::Prop));
    std::memcpy(out.data(), &h, sizeof(h));
    if (ticket) std::memcpy(out.data() + sizeof(h), ticket, proof);
    if (h.prop_count)
        std::memcpy(out.data() + sizeof(h) + proof, m.props.data(), h.prop_count * sizeof(browser::Prop));
    return out;
}

// `ticket` is filled for a member that is not a guest; checking it is the caller's work.
inline bool UnpackMember(const std::vector<uint8_t>& body, friends::Member& m, identity::Ticket& ticket) {
    MemberHead h{};
    if (body.size() < sizeof(h)) return false;
    std::memcpy(&h, body.data(), sizeof(h));
    const size_t proof = h.guest ? 0 : sizeof(identity::Ticket);
    if (h.prop_count > kMaxProps || body.size() != sizeof(h) + proof + h.prop_count * sizeof(browser::Prop))
        return false;
    ticket = {};
    if (proof) std::memcpy(&ticket, body.data() + sizeof(h), proof);
    m = {};
    m.guest = h.guest != 0;
    std::memcpy(m.id.data(), h.id, friends::kIdSize);
    m.nick.assign(h.nick, strnlen(h.nick, friends::kNickSize - 1));
    m.room = h.room;
    m.host_vip = h.host_vip;
    m.room_full = h.room_full != 0;
    m.props.resize(h.prop_count);
    if (h.prop_count)
        std::memcpy(m.props.data(), body.data() + sizeof(h) + proof, h.prop_count * sizeof(browser::Prop));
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

// `data` points into `body`. `to_hub` says which way it came: each way has its own messages.
inline bool UnpackPlayer(const std::vector<uint8_t>& body, bool to_hub, friends::Id& id, uint8_t& type,
                         const uint8_t*& data, size_t& len) {
    PlayerHead h{};
    if (body.size() < sizeof(h)) return false;
    std::memcpy(&h, body.data(), sizeof(h));
    if (h.len > friends::kBodyMax || body.size() != sizeof(h) + h.len) return false;
    const bool from_game = h.type == friends::kSync || h.type == friends::kAction ||
                           h.type == friends::kProfileGet || h.type == friends::kProfile;
    const bool from_service = h.type == friends::kState || h.type == friends::kReply || h.type == friends::kProfile;
    if (to_hub ? !from_game : !from_service) return false;
    std::memcpy(id.data(), h.id, friends::kIdSize);
    type = h.type;
    data = body.data() + sizeof(h);
    len = h.len;
    return true;
}

}  // namespace larecomp::relay_link
