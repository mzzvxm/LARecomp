#pragma once
// The game reads its files through sub_821C4F98 and sub_821C5038, which repeat a failed read until it succeeds. From the first
// failure on, a flag (the byte at kReadFailedFlag) tells the render thread to draw the same frame over and over and never to report
// it done, which is how the console showed its disc error. Nothing ever clears the flag, so one failed read that the next try gets
// past left the game thread waiting for the render thread for ever, with the picture still being drawn. Both functions return only
// once the read has succeeded, so the flag is cleared then. Standard library only, for the test.

#include <cstdint>
#include <mutex>

namespace larecomp::archive {

// A packfile open finds an empty slot, prepares the decoder, then marks
// the slot occupied. Close clears it. Share one lock across both operations
// and all callers, leaving the reads themselves independent.
inline std::mutex packfile_slots;
template <class Change>
void ChangePackfileSlots(Change change) {
    std::lock_guard lock(packfile_slots);
    change();
}

}  // namespace larecomp::archive

#include "archive_read.h"

namespace larecomp::readretry {

inline constexpr uint32_t kReadFailedFlag = 0x8286073C;

// An open stream proved the asset exists. A fresh stream is needed even
// after a partial read. The caller keeps the last stream for normal cleanup.
template<class Close, class Reopen, class Parse>
uint32_t RetryDocument(uint32_t& stream, Close close, Reopen reopen, Parse parse) {
    for (int attempt = 1; attempt <= 3; ++attempt) {
        if (stream) close(stream);
        stream = reopen(attempt);
        if (stream) {
            if (auto document = parse(stream)) return document;
        }
    }
    return 0;
}

// Runs one of the game's reads. True when the flag was set by the time it returned, and has been cleared.
template <typename Read>
bool ReadAndRelease(uint8_t& flag, Read&& read) {
    archive::ForegroundRead active;
    read();
    if (flag == 0) return false;
    flag = 0;
    return true;
}

}  // namespace larecomp::readretry
