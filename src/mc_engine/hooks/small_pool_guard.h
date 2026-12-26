#pragma once
// ===========================================================================
// The guard of the game's small-block pools (small_pool_guard.cpp). Pure: no guest, no SDK; small_pool_guard_test.cpp checks it.
// ===========================================================================
// The game's heap serves blocks of up to 64 bytes from pools. A pool (+0 first chunk, u16 +4 block size, u16 +6 blocks a chunk) has 16 KB
// aligned chunks (+4 next chunk, +8 free blocks, +12 first free block, blocks from +32), and a free block's first word is the next free block, 0
// in the last one. sub_821DE9D8(pool, heap) takes the first free block of the first chunk that has one and reads that word without looking.
//
// A player's game crashed there while it built a car's parts: the first free block of an 8-byte chunk was 0x3E020B6D, a float's bits. Something
// had written into a block while it was free, or past the end of the block before it; who did is not known. This is a guard, not the repair of
// that write: before the game takes a block, a chunk whose free list does not hold together is cut short, and its other free blocks are not used
// again.
// ===========================================================================

#include <cstdint>

namespace mcla::hooks {

inline constexpr uint32_t kPoolChunkBytes = 0x4000;
inline constexpr uint32_t kPoolChunkNext = 4;
inline constexpr uint32_t kPoolChunkFree = 8;
inline constexpr uint32_t kPoolChunkHead = 12;
inline constexpr uint32_t kPoolChunkBlocks = 32;  // where the first block starts

// Whether `address` is the start of one of `chunk`'s blocks.
inline bool IsPoolBlock(uint32_t chunk, uint32_t address, uint32_t block_bytes, uint32_t blocks) {
  if (block_bytes == 0 || address < chunk + kPoolChunkBlocks) return false;
  const uint32_t at = address - chunk - kPoolChunkBlocks;
  return at < kPoolChunkBytes && at % block_bytes == 0 && at / block_bytes < blocks;
}

// Looks at the block the game is about to take from the pool, and cuts a broken free list short. `read(address)` and `write(address, value)` are
// guest words. `damaged(chunk, block, word)` is called for each cut: `block` is the free block whose first word is `word`, or 0 when the chunk's
// own head `word` is no block of it.
template <class Read, class Write, class Damaged>
void GuardPoolTake(Read&& read, Write&& write, Damaged&& damaged, uint32_t pool, uint32_t block_bytes, uint32_t blocks) {
  for (uint32_t chunk = read(pool); chunk != 0; chunk = read(chunk + kPoolChunkNext)) {
    const uint32_t free = read(chunk + kPoolChunkFree);
    if (free == 0) continue;  // full: the game goes to the next one
    const uint32_t head = read(chunk + kPoolChunkHead);
    if (!IsPoolBlock(chunk, head, block_bytes, blocks)) {
      damaged(chunk, 0u, head);
      write(chunk + kPoolChunkFree, 0);
      write(chunk + kPoolChunkHead, 0);
      continue;
    }
    const uint32_t next = read(head);
    if (free > 1 ? !IsPoolBlock(chunk, next, block_bytes, blocks) : next != 0) {
      // The block itself is still good to hand out; what its first word led to is not.
      damaged(chunk, head, next);
      write(head, 0);
      write(chunk + kPoolChunkFree, 1);
    }
    return;
  }
}

}  // namespace mcla::hooks
