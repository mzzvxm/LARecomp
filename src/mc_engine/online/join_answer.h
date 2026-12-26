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

// A join can also give up before the host has been asked to let the player in.
// The game first gets itself ready for the room and numbers its steps.
constexpr const char* JoinSetupStepName(uint32_t step) {
    switch (step) {
    case 1: return "its own session was not created";
    case 2: return "the question about the room's settings could not be asked";
    case 3: return "no usable settings came from the host";
    case 5: return "the room's settings were not taken over";
    default: return "unknown";
    }
}

// The steps of the join itself, after the setup.
constexpr const char* JoinStepName(uint32_t step) {
    switch (step) {
    case 1: return "the game could not get ready for the room";
    case 2: return "the request to join was not sent";
    case 3: return "no acceptance from the host";
    case 4: return "the game refused the host's acceptance";
    case 5: return "the acceptance was not taken over";
    default: return "unknown";
    }
}

// How many of the hosting side's lines may be written. Other players decide how
// often a request arrives, so a host's log takes only so many a minute and then
// says how many it left out.
class JoinLogBudget {
public:
    static constexpr uint32_t kLines = 40;
    static constexpr uint64_t kWindowMs = 60000;

    // False: leave the line out. True: write it; `left_out` is then the number
    // of lines left out since the last one written.
    bool Take(uint64_t now_ms, uint32_t& left_out) {
        if (now_ms - start_ms_ >= kWindowMs) {
            start_ms_ = now_ms;
            used_ = 0;
        }
        if (used_ >= kLines) {
            ++dropped_;
            return false;
        }
        ++used_;
        left_out = dropped_;
        dropped_ = 0;
        return true;
    }

private:
    uint64_t start_ms_ = 0;
    uint32_t used_ = 0;
    uint32_t dropped_ = 0;
};

}  // namespace larecomp::online
