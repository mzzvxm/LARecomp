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
    void Room(bool up, int64_t now = Now()) {
        if (bool(generation_.load() & 1) == up) return;
        if (up) joined_.store(now);
        generation_.fetch_add(1);
    }
    bool AcceptNotice(vote::Reason reason, uint32_t id, int64_t now = Now()) {
        if (reason == vote::Reason::kRelayKick || reason == vote::Reason::kRelayBan) return true;
        const uint32_t room = Current();
        if (!room) return false;
        if (reason != vote::Reason::kVotedOut) return true;
        // A resend can arrive on the other side of the settling deadline.
        const uint64_t notice = (uint64_t(room) << 32) | id;
        if (now - joined_.load() < 30'000) ignored_.store(notice);
        return ignored_.load() != notice;
    }
    uint32_t Generation() const { return generation_.load(); }
    uint32_t Current() const {
        const auto id = generation_.load();
        return (id & 1) ? id : 0;
    }

private:
    std::atomic<uint64_t> ignored_{0};
    std::atomic<int64_t> joined_{0};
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
