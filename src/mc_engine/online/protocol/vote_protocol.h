// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// Vote to kick, inside one room: wire format, shared by the game
// (vote_kick/vote_kick.cpp) and the relay (relay_server.cpp). No SDK, no
// platform headers.
//
// The SDK carries message types 50..59 and all ten are taken, but two of them
// only ever travel one way: a relay without this ignores type 51 from a game,
// and a game without it ignores type 53 from a relay. The votes use those two
// the other way around, so either side can be older than the other.
//
//   game  -> relay  kFromGame   first byte = Ask
//   relay -> game   kFromRelay  first byte = Tell
//
// The relay is the judge. It knows who sent each datagram and who shares a room
// with whom, so a game only says "start" or "yes"; names, counts and the result
// all come from the relay. Nothing is acknowledged: the relay repeats the state
// of a vote until it is over, and the game repeats a question until answered.
//

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace larecomp::vote {

constexpr uint8_t kFromGame = 51;
constexpr uint8_t kFromRelay = 53;

constexpr size_t kNameSize = 16;  // NUL padded
constexpr size_t kRosterMax = 40;
constexpr int64_t kHereEveryMs = 10'000;

enum class Ask : uint8_t {
    kRoster = 1,  // who is in my room
    kStart = 2,
    kCast = 3,
    kHere = 4,  // this game has votes: said every kHereEveryMs, so the relay counts its player
};

enum class Tell : uint8_t {
    kRoster = 1,
    kAnswer = 2,  // what became of a kStart
    kVote = 3,    // the vote of your room, as it stands
    kNotice = 4,  // you were removed, or are being kept out
};

enum class Answer : uint8_t {
    kStarted = 0,
    kTooFew = 1,       // a vote needs three players in the room
    kBusy = 2,         // the room already has one
    kCallerWait = 3,   // you called one a moment ago
    kTargetWait = 4,   // a vote against this player just failed
    kGone = 5,         // the player is not in your room
    kNoVoters = 6,     // nobody else in the room has a game with votes
};

enum class Phase : uint8_t { kOpen = 0, kPassed = 1, kFailed = 2 };

// Whose eyes a kVote is for.
enum class Role : uint8_t {
    kVoter = 0,    // may vote and has not
    kSaidYes = 1,
    kSaidNo = 2,
    kTarget = 3,
    kWatcher = 4,  // came in after the vote began
};

enum class Reason : uint8_t {
    kVotedOut = 1,   // the room voted: leave it now
    kKeptOut = 2,    // still not welcome in that room
    kRelayKick = 3,  // removed from the server by its owner
    kRelayBan = 4,
};

#pragma pack(push, 1)
struct RosterAsk {
    uint8_t ask = uint8_t(Ask::kRoster);
};
struct HereAsk {
    uint8_t ask = uint8_t(Ask::kHere);
};
struct StartAsk {
    uint8_t ask = uint8_t(Ask::kStart);
    uint32_t nonce = 0;  // the same for every resend of one press
    uint32_t target_vip = 0;
};
struct CastAsk {
    uint8_t ask = uint8_t(Ask::kCast);
    uint32_t vote = 0;
    uint8_t yes = 0;
};

constexpr uint8_t kRosterHost = 1;
constexpr uint8_t kRosterYou = 2;
struct RosterEntry {
    uint32_t vip;
    char name[kNameSize];
    uint8_t flags;
};
struct RosterHead {  // `count` entries follow
    uint8_t tell = uint8_t(Tell::kRoster);
    uint8_t count = 0;
};
struct AnswerTell {
    uint8_t tell = uint8_t(Tell::kAnswer);
    uint32_t nonce = 0;
    uint8_t answer = 0;
    uint16_t wait_sec = 0;
};
struct VoteTell {
    uint8_t tell = uint8_t(Tell::kVote);
    uint32_t vote = 0;
    uint8_t phase = 0;
    uint8_t role = 0;
    uint8_t yes = 0, no = 0;
    uint8_t needed = 0;    // yes votes that pass it
    uint8_t eligible = 0;  // players whose vote counts
    uint16_t left_ms = 0;
    char target[kNameSize] = {};
    char caller[kNameSize] = {};
};
struct NoticeTell {
    uint8_t tell = uint8_t(Tell::kNotice);
    uint32_t id = 0;  // the same for every resend of one notice
    uint8_t reason = 0;
    uint32_t left_sec = 0;  // 0 = no end
};
#pragma pack(pop)

constexpr size_t kRosterBytesMax = sizeof(RosterHead) + kRosterMax * sizeof(RosterEntry);
static_assert(kRosterBytesMax <= 1024, "the SDK carries 1024 bytes");

// A fixed-size message, read without trusting its size or alignment.
template <class T>
bool Read(const uint8_t* body, size_t len, T& out) {
    if (len != sizeof(T)) return false;
    std::memcpy(&out, body, sizeof(T));
    return true;
}

// Names come off the wire: printable ASCII, or a stand-in.
inline std::string CleanName(const char (&raw)[kNameSize]) {
    std::string out;
    for (const char c : raw) {
        if (!c) break;
        out += c >= 0x20 && c < 0x7F ? c : '?';
    }
    return out.empty() ? "Player" : out;
}

inline void SetName(char (&out)[kNameSize], std::string_view name) {
    std::memset(out, 0, sizeof(out));
    std::memcpy(out, name.data(), name.size() < kNameSize ? name.size() : kNameSize - 1);
}

}  // namespace larecomp::vote
