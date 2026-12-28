#pragma once

#include <atomic>
#include <cstdint>

namespace larecomp::vote_kick {

// The low bit says a room is up. Even a leave and rejoin between UI frames changes the number.
class Session {
public:
    void ConnectionChanged() { generation_.fetch_add(2); }
    void Room(bool up) {
        if (bool(generation_.load() & 1) != up) generation_.fetch_add(1);
    }
    uint32_t Generation() const { return generation_.load(); }
    uint32_t Current() const {
        const auto id = generation_.load();
        return (id & 1) ? id : 0;
    }

private:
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
