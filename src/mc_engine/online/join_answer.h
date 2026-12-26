// What a host's answer to a request to join its game means. The number travels
// back to the joining player and decides nothing but the log line: the game
// shows the same message for every refusal.
#pragma once

#include <cstdint>

namespace larecomp::online {

// `detail` is the first byte of the data sent with the answer, 0 when there is
// none.
constexpr const char* JoinAnswerName(uint32_t code, uint8_t detail) {
    switch (code) {
    case 0: return "not taking players";
    case 1: return "full";
    case 2: return detail == 'B' ? "removed from this game earlier" : "turned down";
    case 3: return "accepted";
    default: return "unknown";
    }
}

}  // namespace larecomp::online
