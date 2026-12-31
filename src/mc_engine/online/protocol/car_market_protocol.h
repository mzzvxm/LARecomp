// SPDX-License-Identifier: GPL-3.0-only
#pragma once
//
// Buying a copy of another player's car, inside one room: wire format, shared
// by the game (car_market/car_market.cpp) and the relay (relay_server.cpp). No
// SDK, no platform headers.
//
// It rides the message types of the votes to kick (vote_protocol.h), told apart
// by the first byte, which starts at kFirst here. A game or relay without this
// ignores those bytes.
//
// The car itself never travels here: the game already sent it to the whole
// room. Both sides name it by a hash of those bytes (CarHash), and a sale only
// goes through while the seller still offers the very car the buyer has, so a
// seller who changes cars in the middle cannot hand over another one. No price
// travels either: the buyer's game works it out with the rule of Rate My Ride.
//
//   seller  kOffer  who may buy the car driven now; every kOfferEveryMs and on a change
//   buyer   kList   what is for sale in my room        relay  kList
//   buyer   kBuy    this car of this player            relay  kAnswer, with a sale's number
//   buyer   kDone   the car is in my garage, or not    relay  kDoneAck
//   relay   kSold   somebody bought your car           seller kPaid
//
// Every question is repeated until answered, and answering one twice changes
// nothing.
//

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "vote_protocol.h"

namespace larecomp::market {

constexpr uint8_t kFirst = 32;
constexpr int64_t kOfferEveryMs = 10'000;
constexpr size_t kFriendsMax = 40;
constexpr size_t kListMax = 40;

enum class Ask : uint8_t { kOffer = kFirst, kList, kBuy, kDone, kPaid };
enum class Tell : uint8_t { kList = kFirst, kAnswer, kDoneAck, kSold };

enum class Policy : uint8_t { kNobody = 0, kFriends = 1, kEveryone = 2 };

enum class Answer : uint8_t {
    kApproved = 0,
    kGone = 1,        // the player is not in your room
    kNotForSale = 2,  // or not to you
    kChanged = 3,     // the seller drives another car now
    kWait = 4,        // you bought one a moment ago
    kAlready = 5,     // you have this car from this player already
    kEnough = 6,      // enough of this player's cars for one day
};

#pragma pack(push, 1)
struct OfferAsk {  // `count` addresses follow, the friends in the room, with Policy::kFriends
    uint8_t ask = uint8_t(Ask::kOffer);
    uint8_t policy = 0;
    uint64_t car = 0;
    uint32_t vehicle = 0;
    uint8_t count = 0;
};
struct ListAsk {
    uint8_t ask = uint8_t(Ask::kList);
};
struct BuyAsk {
    uint8_t ask = uint8_t(Ask::kBuy);
    uint32_t nonce = 0;  // the same for every resend of one press
    uint32_t seller_vip = 0;
    uint64_t car = 0;
};
struct DoneAsk {
    uint8_t ask = uint8_t(Ask::kDone);
    uint32_t sale = 0;
    uint8_t bought = 0;
};
struct PaidAsk {
    uint8_t ask = uint8_t(Ask::kPaid);
    uint32_t sale = 0;
};

struct ListEntry {
    uint32_t vip = 0;
    uint64_t car = 0;
    uint32_t vehicle = 0;
};
struct ListHead {  // `count` entries follow: only the cars this player may buy
    uint8_t tell = uint8_t(Tell::kList);
    uint8_t count = 0;
};
struct AnswerTell {
    uint8_t tell = uint8_t(Tell::kAnswer);
    uint32_t nonce = 0;
    uint8_t answer = 0;
    uint32_t sale = 0;
    uint16_t wait_sec = 0;
};
struct DoneAckTell {
    uint8_t tell = uint8_t(Tell::kDoneAck);
    uint32_t sale = 0;
};
struct SoldTell {
    uint8_t tell = uint8_t(Tell::kSold);
    uint32_t sale = 0;
    char buyer[vote::kNameSize] = {};
};
#pragma pack(pop)

constexpr size_t kOfferBytesMax = sizeof(OfferAsk) + kFriendsMax * sizeof(uint32_t);
constexpr size_t kListBytesMax = sizeof(ListHead) + kListMax * sizeof(ListEntry);
static_assert(kListBytesMax <= 1024 && kOfferBytesMax <= 1024, "the SDK carries 1024 bytes");

inline bool IsMarket(const uint8_t* body, size_t len) { return len && body[0] >= kFirst; }

inline bool ValidRequest(const uint8_t* body, size_t len) {
    if (!len) return false;
    switch (Ask(body[0])) {
        case Ask::kOffer:
            return len >= sizeof(OfferAsk) && body[1] <= uint8_t(Policy::kEveryone) &&
                   body[sizeof(OfferAsk) - 1] <= kFriendsMax &&
                   len == sizeof(OfferAsk) + body[sizeof(OfferAsk) - 1] * sizeof(uint32_t);
        case Ask::kList: return len == sizeof(ListAsk);
        case Ask::kBuy: return len == sizeof(BuyAsk);
        case Ask::kDone: return len == sizeof(DoneAsk) && body[sizeof(DoneAsk) - 1] <= 1;
        case Ask::kPaid: return len == sizeof(PaidAsk);
    }
    return false;
}

// The description is a bit stream, high bit first. Three of its words are the CarConfig's notes of what changed
// (+24, +2128 and +8084), which its constructor leaves as they were: the same car goes to two players with
// other bits there. They are not part of the car's name.
//   bit 0      +24
//   bit 5505   +2128, after fields that always take the same room
//   +8084      before the last ones: three words, a bit, the vehicle's name and the car's
constexpr size_t kNotesBits = 32, kPaintNotesAt = 5505;
constexpr size_t kVehicleNameBytes = 32, kCarNameBytes = 34;

inline uint8_t StreamByte(const uint8_t* bytes, size_t bit) {
    const unsigned shift = bit & 7;
    return uint8_t(shift ? bytes[bit / 8] << shift | bytes[bit / 8 + 1] >> (8 - shift) : bytes[bit / 8]);
}

// Where a name that ends at bit `end` begins, with the byte that tells its length; 0 when none does.
inline size_t NameStart(const uint8_t* bytes, size_t end, size_t longest) {
    for (size_t n = 1; n <= longest && end >= 8 * (n + 1); ++n) {
        if (n > 1 && StreamByte(bytes, end - 8 * n) == 0) return 0;  // only the last byte is a zero
        const size_t start = end - 8 * (n + 1);
        // A name cut at the longest has no zero.
        if (StreamByte(bytes, start) == n && (StreamByte(bytes, end - 8) == 0 || n == longest)) return start;
    }
    return 0;
}

// Where the word of +8084 begins; 0 when the end does not read as a description's.
inline size_t LastNotesAt(const uint8_t* bytes, size_t size) {
    constexpr size_t kBetween = 1 + 3 * 32 + kNotesBits;
    for (size_t spare = 0; spare < 8 && size * 8 > spare; ++spare) {
        const size_t car = NameStart(bytes, size * 8 - spare, kCarNameBytes);
        const size_t vehicle = car ? NameStart(bytes, car, kVehicleNameBytes) : 0;
        if (vehicle > kBetween) return vehicle - kBetween;
    }
    return 0;
}

// Names one car, from the description the game sends. The spare bits of the last byte are left as they were
// too, so that byte is not part of the name either. Never 0.
inline uint64_t CarHash(const uint8_t* bytes, size_t size) {
    uint64_t h = 0xCBF29CE484222325ull;
    const auto add = [&](uint8_t b) { h = (h ^ b) * 0x100000001B3ull; };
    const size_t last = LastNotesAt(bytes, size);
    const auto outside = [&](size_t i, size_t from) {  // the bits of byte i that are not in the word at `from`
        uint8_t kept = 0xFF;
        for (size_t bit = 0; bit < 8; ++bit)
            if (i * 8 + bit >= from && i * 8 + bit < from + kNotesBits) kept &= uint8_t(~(0x80u >> bit));
        return kept;
    };
    for (size_t i = 0; i + 1 < size; ++i) {
        uint8_t b = bytes[i] & outside(i, 0) & outside(i, kPaintNotesAt);
        if (last) b &= outside(i, last);
        add(b);
    }
    for (int i = 0; i < 4; ++i) add(uint8_t(uint32_t(size) >> (8 * i)));
    return h ? h : 1;
}

// Names a vehicle ("vp_aud_r8_08"), whatever the case. The game puts another car in the place of one it does
// not have; this is how the buyer's side tells.
inline uint32_t VehicleHash(std::string_view name) {
    uint32_t h = 0x811C9DC5u;
    for (const char c : name) h = (h ^ uint8_t(c >= 'A' && c <= 'Z' ? c + 32 : c)) * 0x01000193u;
    return h;
}

}  // namespace larecomp::market
