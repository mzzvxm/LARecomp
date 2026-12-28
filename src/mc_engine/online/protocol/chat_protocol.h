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

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <string_view>

namespace larecomp::chat {

constexpr uint8_t kChatSend = 50;
constexpr uint8_t kChatSendAck = 51;
constexpr uint8_t kChatDeliver = 52;
constexpr uint8_t kChatDeliverAck = 53;

constexpr size_t kTextMax = 240;  // bytes of UTF-8
constexpr size_t kNameMax = 15;   // bytes of the gamertag
constexpr size_t kQueueMax = 16;  // lines waiting for one destination

// Prefix for a driver reporting repairs to their own car.
constexpr std::string_view kCarNotice = "[car guard] ";

constexpr int64_t kResendMs = 400;
constexpr int kTries = 8;  // the first send included

// The relay's budget per sender: a burst of kBurst, then one line per kRefillMs.
constexpr int kBurst = 4;
constexpr int64_t kRefillMs = 700;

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

// One direction of a stop-and-wait line: what is queued, and when the head was
// last sent. T is the payload.
template <class T>
class Outbox {
public:
    // False when the queue is full.
    bool Push(T item) {
        if (queue_.size() >= kQueueMax) return false;
        queue_.push_back({++next_id_, std::move(item)});
        return true;
    }
    // Numbers start at `seed` + 1, so a new process does not repeat the numbers
    // the other side remembers from the old one.
    void Seed(uint32_t seed) { next_id_ = seed; }
    // Calls send(id, item) when the head is due. Returns true when the head was
    // given up (never acknowledged) by this call.
    template <class F>
    bool Tick(int64_t now, F&& send) {
        if (queue_.empty() || now < due_) return false;
        if (tries_ >= kTries) {
            Pop();
            return true;
        }
        ++tries_;
        due_ = now + kResendMs;
        send(queue_.front().id, queue_.front().item);
        return false;
    }
    void Ack(uint32_t id) {
        if (!queue_.empty() && tries_ > 0 && queue_.front().id == id) Pop();
    }
    template <class Predicate>
    void DropIf(Predicate drop) {
        if (queue_.empty()) return;
        if (drop(queue_.front().item)) {
            tries_ = 0;
            due_ = 0;
        }
        std::erase_if(queue_, [&](const auto& entry) { return drop(entry.item); });
    }
    void Clear() {
        queue_.clear();
        tries_ = 0;
        due_ = 0;
    }
    size_t size() const { return queue_.size(); }

private:
    struct Entry {
        uint32_t id;
        T item;
    };
    void Pop() {
        queue_.pop_front();
        tries_ = 0;
        due_ = 0;
    }
    std::deque<Entry> queue_;
    uint32_t next_id_ = 0;
    int tries_ = 0;
    int64_t due_ = 0;
};

// Keep the sender in the name field. Only strip the marker from a garage
// repair in the form produced by TellAboutOurs and Report::Short.
inline std::string_view CarNoticeBody(std::string_view text) {
    if (!text.starts_with(kCarNotice)) return {};
    text.remove_prefix(kCarNotice.size());
    constexpr std::string_view lead = "rigged ", middle = ", back to street legal (";
    const auto split = text.find(middle);
    if (!text.starts_with(lead) || split == text.npos || split <= lead.size() || !text.ends_with(')')) return {};
    auto details = text.substr(split + middle.size());
    if (details.empty()) return {};
    details.remove_suffix(1);
    const auto repair = [](std::string_view part) {
        const auto colon = part.find(": ");
        const auto arrow = part.find(" -> ");
        if (colon == part.npos || arrow == part.npos || arrow <= colon + 2 || arrow + 4 >= part.size()) return false;
        const auto label = part.substr(0, colon);
        const auto before = part.substr(colon + 2, arrow - colon - 2);
        const auto after = part.substr(arrow + 4);
        const auto number = [](std::string_view s) {
            return s.find_first_of("0123456789") != s.npos && s.find_first_not_of("0123456789.+-e%") == s.npos;
        };
        if (!number(before) && before != "NaN" && before != "inf" && before != "-inf") return false;
        if (!number(after) && after != "off" && after != "Gloss") return false;
        for (auto known : {"engine upgrade", "transmission upgrade", "suspension upgrade", "brake upgrade",
                           "tire upgrade", "performance boost", "grip", "paint type", "camber", "ride height",
                           "tire width", "rim size", "tire profile"})
            if (label == known) return true;
        return false;
    };
    const auto comma = details.find(", ");
    if (!repair(details.substr(0, comma))) return {};
    if (comma != details.npos) {
        details.remove_prefix(comma + 2);
        const auto more = details.find(" and ");
        if (!repair(details.substr(0, more))) return {};
        if (more != details.npos) {
            details.remove_prefix(more + 5);
            if (!details.ends_with(" more") || details.size() <= 5) return {};
            details.remove_suffix(5);
            if (details.find_first_not_of("0123456789") != details.npos) return {};
        }
    }
    return text;
}

// One echo per automatic line, even when the line has to be sent again.
class NoticeEchoes {
    struct Pending {
        uint32_t id;
        std::string sender, text;
        int64_t until;
    };
    std::deque<Pending> pending_;

public:
    void Sent(uint32_t id, const std::string& sender, const std::string& text, int64_t now) {
        if (have_last_ && id == last_) return;
        have_last_ = true;
        last_ = id;
        if (pending_.size() >= kQueueMax) pending_.pop_front();
        pending_.push_back({id, sender, text, now + static_cast<int64_t>(kQueueMax) * kTries * kResendMs});
    }
    void Failed() {
        if (!pending_.empty() && pending_.back().id == last_) pending_.pop_back();
    }
    bool Take(const std::string& sender, const std::string& text, int64_t now) {
        while (!pending_.empty() && pending_.front().until <= now) pending_.pop_front();
        for (auto it = pending_.begin(); it != pending_.end(); ++it) {
            if (it->sender != sender || it->text != text) continue;
            pending_.erase(it);
            return true;
        }
        return false;
    }

private:
    bool have_last_ = false;
    uint32_t last_ = 0;
};

// The relay's side of one player's incoming lines: the duplicate and rate rules.
class Intake {
public:
    enum class Result {
        kForward,    // new: acknowledge and forward
        kDuplicate,  // already forwarded: acknowledge only
        kTooFast,    // no budget: stay silent, the resend tries again
        kBad,        // unusable text: acknowledge, so it is not resent
    };
    Result Take(uint32_t seq, std::string_view text, int64_t now) {
        if (seen_ && seq == last_) return Result::kDuplicate;
        if (!ValidText(text)) return Result::kBad;
        if (refill_at_ == 0) refill_at_ = now;
        while (tokens_ < kBurst && now - refill_at_ >= kRefillMs) {
            ++tokens_;
            refill_at_ += kRefillMs;
        }
        if (tokens_ >= kBurst) refill_at_ = now;
        if (tokens_ <= 0) return Result::kTooFast;
        --tokens_;
        seen_ = true;
        last_ = seq;
        return Result::kForward;
    }

private:
    bool seen_ = false;
    uint32_t last_ = 0;
    int tokens_ = kBurst;
    int64_t refill_at_ = 0;
};

}  // namespace larecomp::chat
