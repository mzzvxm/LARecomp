#pragma once

#include <cstdint>

namespace larecomp::race_ranks {

// The rank calculation walks count entries, but a departing racer can
// still own a later slot. Check the slot itself before using its racer.
template <class Entry>
bool HasRacer(int32_t index, uint32_t count, int32_t capacity, Entry entry) {
    return index >= 0 && index < capacity && count <= uint32_t(capacity) && entry(index);
}

}  // namespace larecomp::race_ranks
