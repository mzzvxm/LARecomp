// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstdint>
#include <deque>
#include <string>

namespace larecomp::chat {

// All producers and the UI select a room under the same inbox lock. A delayed
// callback from a previous room must not clear a newer room's messages.
template <class Line>
struct RoomQueue {
    uint32_t room = 0;
    std::deque<Line> lines;
    std::deque<Line> notes;
    std::deque<std::string> says;
    std::deque<uint32_t> acked;
    uint32_t last_id = 0;
    bool has_last = false;

    bool Select(uint32_t origin, uint32_t current) {
        if (origin != current) return false;
        if (room != current) {
            *this = {};
            room = current;
        }
        return true;
    }

    template <class Push>
    void ForwardReports(Push push) {
        while (!says.empty()) {
            if (!push(says.front())) break;
            says.pop_front();
        }
    }

    bool Ready(uint32_t origin, uint32_t current, bool connected, bool expired) {
        if (!Select(origin, current)) return false;
        if (expired) *this = {};
        return connected && !expired;
    }
};

}  // namespace larecomp::chat
