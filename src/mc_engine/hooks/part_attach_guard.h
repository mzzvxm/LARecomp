#pragma once
// sub_82357600 asks whether a part of a car carries a named point. It asks sub_82360F88 for the part and, when
// there is one, reads the instance the attach (sub_8235CBD0) made for that slot without testing it. The attach
// leaves that pointer null when the part was not there at the time it looked, so the two can disagree: the part
// arrived in between, or the car asked about is not the car that was attached.
#include <cstdint>

namespace larecomp::part_attach {

inline constexpr uint32_t kSlots = 55;
// A part that is there with no instance wants the attach run again, a few times at most.
inline constexpr int kRedoLimit = 3;

// Where the car keeps the instance of `slot`. The attach makes two per slot; `r7` chooses between them.
inline uint32_t InstanceAt(uint32_t car, uint32_t slot, uint32_t r7) {
    const uint32_t set = (r7 & 0xFF) == 0 ? 1 : 0;
    return car + 4 * (1685 + kSlots * set + slot);
}

struct Missing {
    bool report;  // say so in the log
    bool redo;    // ask for the attach again
};

// What to do about a slot with no instance. Without the part there is nothing wrong: the game would have
// answered "no" itself. `earlier` is how often this car was already sent back for another attach.
inline Missing OnMissingInstance(bool part_there, int earlier) {
    if (!part_there) return {false, false};
    return {earlier < kRedoLimit, earlier < kRedoLimit};
}

// Whether a car's count starts again: an attach that was pending when it was entered, ran (so is no longer
// pending) and left no part without its instance has put right what the count was for.
inline bool StartsCountAgain(bool pending_on_entry, bool pending_on_exit, bool mismatch) {
    return pending_on_entry && !pending_on_exit && !mismatch;
}

}  // namespace larecomp::part_attach
