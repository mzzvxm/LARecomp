// Reads that failed while the mod loader was building.
//
// A file that is there and cannot be read (held by another program, a disk
// error, data that does not unpack) can leave a built wheel, car or character
// short of something, and the same build may well come out right at the next
// start. The readers note each such failure here; an item that saw one is not
// cached and the player is told (build_cache.h CachedStep). A file that is
// simply not there is not a failure: the loader looks for many that no mod
// ships.
//
// Per thread, and header only: rpf3.cpp is also built into tools that have
// nothing else of the loader.
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace mc::modloader {

inline std::vector<std::string>& ReadFailures() {
    thread_local std::vector<std::string> failures;
    return failures;
}

// `what` names the file for the log and the on-screen warning.
inline void NoteReadFailure(std::string what) {
    ReadFailures().push_back(std::move(what));
}

}  // namespace mc::modloader
