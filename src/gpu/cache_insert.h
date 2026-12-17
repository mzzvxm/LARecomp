#pragma once
// ===========================================================================
// The object a keyed cache holds after an insert.
//
// A cache that looks a key up, makes the object on a miss and stores it hands the caller a pointer. Taking that pointer from the
// object it made (`raw = made.get(); map.emplace(key, std::move(made)); return raw;`) is only right when the insert took the
// object. When the map already holds an equal key, emplace keeps the old entry and leaves the offered object to its owner, which
// destroys it at the end of the scope: the caller is then given a pointer to a dead object. The lookup that missed and the insert
// that found the key can disagree when the key's hash is not the same value in both places (src/gpu/xxhash_inline.h), and the
// harm is a use after free in the frame, so the pointer comes from the map.
//
// Held offers the value and returns what the map holds for the key afterwards: the offered object when the key was free,
// otherwise the object that was there (the offered one is left with its owner, which drops it). `inserted`, when given, says
// which. The map's mapped type is a smart pointer (anything whose get() gives the pointer the caller wants).
// ===========================================================================

#include <utility>

namespace mcla::gpu::cache_insert {

template <class Map, class Value>
auto* Held(Map& map, const typename Map::key_type& key, Value&& value, bool* inserted = nullptr) {
  auto result = map.emplace(key, std::forward<Value>(value));
  if (inserted) {
    *inserted = result.second;
  }
  return result.first->second.get();
}

}  // namespace mcla::gpu::cache_insert
