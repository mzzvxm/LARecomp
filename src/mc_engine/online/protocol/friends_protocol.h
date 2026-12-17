// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// Friends over the relay: wire format shared by the game (friends/friends.cpp)
// and the relay (relay_server.cpp). No SDK, no platform headers.
//
// The messages ride the SDK's title channel (rex/xam/title_channel.h, types
// 50..59; chat has 50..53), so the relay knows who sent each one: the address is
// proven by the ping, and the player's key by the nick check. A player's
// friend id IS that public key; a relay without the nick check has no friends.
//
// The list lives on the player's PC. The relay keeps only what the connected
// players sent, in memory, and forgets it when they leave.
//
//   game  -> relay  kSync    the whole watch list, in parts
//   relay -> game   kState   what the relay can tell, in parts
//   game  -> relay  kAction  invite, join, ...
//   relay -> game   kReply   the answer to an action
//
// Everything is UDP with no acks: the sync repeats, actions are resent until
// answered, and both are safe to receive twice.
//

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "../../../../thirdparty/monocypher/monocypher.h"
#include "browser_protocol.h"

namespace larecomp::friends {

constexpr uint8_t kSync = 54;
constexpr uint8_t kState = 55;
constexpr uint8_t kAction = 56;
constexpr uint8_t kReply = 57;
constexpr uint8_t kFirstType = kSync;
constexpr uint8_t kLastType = kReply;

constexpr size_t kBodyMax = 1024;  // the SDK's limit for a title message
constexpr size_t kIdSize = 32;
constexpr size_t kNickSize = 16;  // 15 + NUL
constexpr size_t kCodeChars = 10;
constexpr size_t kCodeSize = kCodeChars + 1;
constexpr size_t kCarSize = 24;   // car name, NUL padded
constexpr size_t kSigSize = 64;   // at the end of kSync and kAction

constexpr size_t kMaxFriends = 100;
constexpr size_t kMaxPendingOut = 20;
constexpr size_t kMaxPendingCodes = 20;
constexpr size_t kMaxBlocked = 150;
constexpr size_t kMaxIncoming = 50;

constexpr int64_t kSyncEveryMs = 8000;
constexpr int64_t kStateStaleMs = 3 * kSyncEveryMs;
constexpr int64_t kInviteLifeMs = 120000;

enum class Visibility : uint8_t { kOnline = 0, kOffline = 1, kSessionOnly = 2 };
enum class JoinPolicy : uint8_t { kFriends = 0, kInviteOnly = 1, kNobody = 2 };

enum SyncFlags : uint8_t {
    kSyncInboxClosed = 0x01,  // no friend requests
    kSyncCodeEnabled = 0x02,  // others may add me by code
    kSyncShowLastSeen = 0x04,
    kSyncHidePresence = 0x08,  // friends see "online" and nothing else
};

enum class Activity : uint8_t { kUnknown = 0, kFreeRoam = 1, kRace = 2, kGarage = 3, kMenu = 4 };

enum class EntryKind : uint8_t { kFriend = 1, kPendingOut = 2, kBlocked = 3, kCode = 4 };

enum StateStatus : uint8_t { kStateOk = 0, kStateNotVerified = 1 };

enum StateFlags : uint16_t {
    kMutual = 0x01,
    kOnline = 0x02,
    kRoomOpen = 0x04,   // in a session this player may join
    kIncoming = 0x08,   // asks to be a friend
    kInvited = 0x10,    // invites to its session
    kInMyRoom = 0x20,   // plays in the same session
    kShowLastSeen = 0x40,
    kFromCode = 0x80,   // `code` is one of my pending codes, `id` is who it is
    kGuest = 0x100,     // in my session with no proven identity: `id` is a stand-in
};

enum class Op : uint8_t { kInvite = 1, kJoin = 2, kDismiss = 3 };

#pragma pack(push, 1)
struct SyncHead {
    uint32_t seq;
    uint8_t part, parts;
    uint8_t visibility, policy, flags;
    uint32_t code_epoch;  // a new one kills the old friend code
    uint8_t activity;     // Activity
    char car[kCarSize];
    uint8_t count;
};
struct SyncEntry {
    uint8_t kind;          // EntryKind
    uint8_t id[kIdSize];   // kCode: the code, NUL padded
};
struct StateHead {
    uint32_t seq;          // of the sync it answers
    uint8_t part, parts;
    uint8_t status;        // StateStatus
    uint8_t count;
    char code[kCodeSize];  // my own friend code
    uint8_t self[kIdSize];
};
struct StateEntry {
    uint8_t id[kIdSize];
    char nick[kNickSize];
    uint16_t flags;        // StateFlags
    char code[kCodeSize];  // kFromCode
    uint8_t activity;      // Activity, a friend who shows it
    char car[kCarSize];
};
struct ActionBody {
    uint32_t seq;
    uint8_t op;  // Op
    uint8_t id[kIdSize];
};
struct ReplyBody {
    uint32_t seq;
    uint8_t op;
    uint8_t ok;  // kInvite says ok whatever happened
    uint32_t host_vip;
    uint8_t id[kIdSize];
    uint8_t prop_count;
    browser::Prop props[browser::kRoomProps];  // the room's, for the join
};
#pragma pack(pop)

constexpr size_t kSyncPerPart = (kBodyMax - sizeof(SyncHead) - kSigSize) / sizeof(SyncEntry);
constexpr size_t kStatePerPart = (kBodyMax - sizeof(StateHead)) / sizeof(StateEntry);
constexpr size_t kMaxSyncParts =
    (kMaxFriends + kMaxPendingOut + kMaxPendingCodes + kMaxBlocked + kSyncPerPart - 1) / kSyncPerPart;
static_assert(sizeof(ReplyBody) <= kBodyMax);

// The friend code: 10 characters of the hash of (id, epoch), no 0/O/1/I. The
// relay matches it against the connected players, so it needs no table.
inline std::string CodeFor(const uint8_t* id, uint32_t epoch) {
    static const char kAlphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    uint8_t in[kIdSize + 4];
    std::memcpy(in, id, kIdSize);
    for (int i = 0; i < 4; ++i) in[kIdSize + i] = static_cast<uint8_t>(epoch >> (8 * i));
    uint8_t hash[8];
    crypto_blake2b(hash, sizeof(hash), in, sizeof(in));
    uint64_t bits = 0;
    for (uint8_t b : hash) bits = bits << 8 | b;
    std::string code;
    for (size_t i = 0; i < kCodeChars; ++i) code += kAlphabet[bits >> (5 * i) & 31];
    return code;
}

// kSync and kAction are signed with the player's key (the friend id is its
// public half), over a fixed prefix, the message type and the body.
inline std::string SignedText(uint8_t type, const uint8_t* body, size_t len) {
    std::string text = "larecomp-friends";
    text += static_cast<char>(type);
    text.append(reinterpret_cast<const char*>(body), len);
    return text;
}
inline void SignBody(uint8_t type, std::vector<uint8_t>& body, const uint8_t (&secret)[64]) {
    const std::string text = SignedText(type, body.data(), body.size());
    uint8_t sig[kSigSize];
    crypto_eddsa_sign(sig, secret, reinterpret_cast<const uint8_t*>(text.data()), text.size());
    body.insert(body.end(), sig, sig + kSigSize);
}
// True when the signature at the end of `body` is `id`'s. The message is `len - kSigSize` bytes of it.
inline bool CheckBody(uint8_t type, const uint8_t* body, size_t len, const uint8_t* id) {
    if (len < kSigSize) return false;
    const std::string text = SignedText(type, body, len - kSigSize);
    return crypto_eddsa_check(body + len - kSigSize, id, reinterpret_cast<const uint8_t*>(text.data()),
                              text.size()) == 0;
}

// What a player typed, made comparable: upper case, no spaces or dashes. Empty
// when it cannot be a code.
inline std::string CleanCode(std::string_view typed) {
    std::string out;
    for (char c : typed) {
        if (c == ' ' || c == '-') continue;
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        const bool ok = (c >= 'A' && c <= 'Z' && c != 'I' && c != 'O') || (c >= '2' && c <= '9');
        if (!ok) return {};
        out += c;
    }
    return out.size() == kCodeChars ? out : std::string();
}

}  // namespace larecomp::friends
