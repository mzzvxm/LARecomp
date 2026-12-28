#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

#include "../protocol/vote_protocol.h"

namespace larecomp::vote_kick {

// The low bit says a room is up. Even a leave and rejoin between UI frames changes the number.
class Session {
public:
    void ConnectionChanged() { generation_.fetch_add(2); }
    static int64_t Now() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    // `number` is the game's room (online::room_generation). The session flag can drop for a moment inside one
    // room, on a loading screen for example, and that does not make the player new in it.
    void Room(bool up, uint32_t number, int64_t now = Now()) {
        if (up && number_.load() != number) {
            joined_.store(now);
            number_.store(number);
        }
        if (bool(generation_.load() & 1) != up) generation_.fetch_add(1);
    }
    bool AcceptNotice(vote::Reason reason, uint32_t id, int64_t now = Now()) {
        if (reason == vote::Reason::kRelayKick || reason == vote::Reason::kRelayBan) return true;
        if (!Current()) return false;
        if (reason != vote::Reason::kVotedOut) return true;
        // A resend can arrive on the other side of the settling deadline.
        const uint64_t notice = (uint64_t(number_.load()) << 32) | id;
        if (now - joined_.load() < 30'000) ignored_.store(notice);
        return ignored_.load() != notice;
    }
    uint32_t Generation() const { return generation_.load(); }
    uint32_t Current() const {
        const auto id = generation_.load();
        return (id & 1) ? id : 0;
    }

private:
    static constexpr uint32_t kNoRoom = 0xFFFFFFFF;
    std::atomic<uint64_t> ignored_{~uint64_t(0)};
    std::atomic<int64_t> joined_{0};
    std::atomic<uint32_t> number_{kNoRoom};
    std::atomic<uint32_t> generation_{0};
};

inline Session session;

class RoomAction {
public:
    void Queue(uint32_t room, uint32_t value) { pending_.store((uint64_t(room) << 32) | value); }
    uint32_t Take(uint32_t room) {
        const auto action = pending_.exchange(0);
        return room && (action >> 32) == room ? uint32_t(action) : 0;
    }

private:
    std::atomic<uint64_t> pending_{0};
};

}  // namespace larecomp::vote_kick
