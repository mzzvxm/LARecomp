#pragma once
// The rules for the text pool of the game's UI movies (rage::swfCONTEXT's "string" pool).
//
// Every movie context has one: 16-byte blocks holding 12 characters and a pointer to the next block, linked into a free
// list when the context is made. A text takes one block per 12 characters. The movie scripts take blocks for every text
// they put together (joining, cutting, turning a code into a character) and for every variable the game sets, and the
// game only gives back the ones a text field or a drawing call owns. A movie that stays loaded long enough therefore
// runs out, and the game's own answer is its fatal routine ("string pool is full").
//
// The blocks a script made cannot be given back: values and variables share them without a count. So a pool that has run
// out is given more blocks instead, up to a limit, and past the limit the text is shortened or left empty.
//
// Nothing here needs the game or the SDK: it works on a pointer to the guest's memory. The test is
// swf_string_pool_rules_test.cpp.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace larecomp::swf_pool {

// The pool, inside its context.
inline constexpr uint32_t kCapacity = 4;  // u16, blocks made with the context
inline constexpr uint32_t kFree = 6;      // u16, blocks on the free list
inline constexpr uint32_t kHead = 12;     // u32, first free block; a free block's first word is the next free one
// A block.
inline constexpr uint32_t kTextBytes = 12;
inline constexpr uint32_t kNext = 12;  // u32, next block of the same text
inline constexpr uint32_t kBlockBytes = 16;

// The free count is 16 bits wide, so a pool never holds more blocks than this: 1 MB of guest memory.
inline constexpr uint32_t kMostBlocks = 0xFFFF;
// Added at a time (16 KB).
inline constexpr uint32_t kGrowBlocks = 1024;

inline uint32_t Load32(const uint8_t* base, uint32_t at) {
  const uint8_t* p = base + at;
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}
inline void Store32(uint8_t* base, uint32_t at, uint32_t value) {
  uint8_t* p = base + at;
  p[0] = uint8_t(value >> 24);
  p[1] = uint8_t(value >> 16);
  p[2] = uint8_t(value >> 8);
  p[3] = uint8_t(value);
}
inline uint16_t Load16(const uint8_t* base, uint32_t at) {
  return uint16_t((uint32_t(base[at]) << 8) | base[at + 1]);
}
inline void Store16(uint8_t* base, uint32_t at, uint16_t value) {
  base[at] = uint8_t(value >> 8);
  base[at + 1] = uint8_t(value);
}

// What we keep beside one pool.
struct Book {
  uint32_t added = 0;    // blocks given to it after its context was made
  uint32_t highest = 0;  // most blocks in use at once
  uint32_t cut = 0;      // texts shortened or left empty
};

inline uint32_t Blocks(const uint8_t* base, uint32_t pool, const Book& book) {
  return Load16(base, pool + kCapacity) + book.added;
}
inline uint32_t InUse(const uint8_t* base, uint32_t pool, const Book& book) {
  const uint32_t blocks = Blocks(base, pool, book);
  const uint32_t free = Load16(base, pool + kFree);
  return free < blocks ? blocks - free : 0;
}

// How many blocks a pool that has run out is given: 0 when it is at its limit.
inline uint32_t GrowBy(uint32_t blocks, uint32_t limit) {
  if (limit > kMostBlocks) limit = kMostBlocks;
  if (blocks >= limit) return 0;
  const uint32_t room = limit - blocks;
  return room < kGrowBlocks ? room : kGrowBlocks;
}

// Puts `count` new blocks at guest address `at` in front of the pool's free list.
inline void AddBlocks(uint8_t* base, uint32_t pool, Book& book, uint32_t at, uint32_t count) {
  if (!count) return;
  std::memset(base + at, 0, size_t(count) * kBlockBytes);
  for (uint32_t i = 0; i + 1 < count; ++i) Store32(base, at + i * kBlockBytes, at + (i + 1) * kBlockBytes);
  Store32(base, at + (count - 1) * kBlockBytes, Load32(base, pool + kHead));
  Store32(base, pool + kHead, at);
  Store16(base, pool + kFree, uint16_t(Load16(base, pool + kFree) + count));
  book.added += count;
}

// The first free block, emptied and taken off the list; 0 when there is none.
inline uint32_t Take(uint8_t* base, uint32_t pool) {
  const uint32_t block = Load32(base, pool + kHead);
  if (!block) return 0;
  Store32(base, pool + kHead, Load32(base, block));
  Store16(base, pool + kFree, uint16_t(Load16(base, pool + kFree) - 1));
  std::memset(base + block, 0, kBlockBytes);
  return block;
}

// The game's "copy this text into the pool" (sub_825EFF20): the first block of a chain holding `text`, or `empty` when
// not one block could be had. `more` is asked for blocks when the pool has none left; it returns whether it added any.
// `empty` is a block of zeros outside every pool, which is never given back to one (the caller of the free sees to it),
// because the game's readers do not take a text without a block.
template <class More>
inline uint32_t MakeText(uint8_t* base, uint32_t pool, uint32_t text, Book& book, uint32_t empty, More&& more) {
  uint32_t length = 0;
  while (base[text + length]) ++length;
  const uint32_t wanted = length / kTextBytes + 1;

  uint32_t first = 0;
  uint32_t last = 0;
  for (uint32_t i = 0; i < wanted; ++i) {
    uint32_t block = pool ? Take(base, pool) : 0;
    if (!block && pool && more()) block = Take(base, pool);
    if (!block) {
      ++book.cut;
      break;
    }
    const uint32_t from = i * kTextBytes;
    const uint32_t left = length - from;
    std::memcpy(base + block, base + text + from, left < kTextBytes ? left : kTextBytes);
    if (last) {
      Store32(base, last + kNext, block);
    } else {
      first = block;
    }
    last = block;
  }
  if (pool) {
    const uint32_t used = InUse(base, pool, book);
    if (used > book.highest) book.highest = used;
  }
  return first ? first : empty;
}

}  // namespace larecomp::swf_pool
