// small_pool_guard.h without the game: the game's own way of taking and giving back a block, on a made-up chunk, with and without a stray write.

#include <cstdint>
#include <cstdio>
#include <map>

#include "small_pool_guard.h"

namespace {

using namespace mcla::hooks;

constexpr uint32_t kPool = 0x1000, kChunk = 0x40004000, kOther = 0x40008000, kBytes = 8, kBlocks = 4;

int g_failures = 0;
int g_reports = 0;
std::map<uint32_t, uint32_t> g_guest;

void Expect(bool good, const char* what) {
    if (good) return;
    std::printf("FAILED: %s\n", what);
    ++g_failures;
}

uint32_t Block(uint32_t chunk, uint32_t i) { return chunk + kPoolChunkBlocks + i * kBytes; }

// Every block free, linked in order, as a new chunk has them.
void Make(uint32_t chunk, uint32_t next_chunk) {
    g_guest[chunk + kPoolChunkNext] = next_chunk;
    g_guest[chunk + kPoolChunkFree] = kBlocks;
    g_guest[chunk + kPoolChunkHead] = Block(chunk, 0);
    for (uint32_t i = 0; i < kBlocks; ++i) g_guest[Block(chunk, i)] = i + 1 < kBlocks ? Block(chunk, i + 1) : 0;
}

void Guard() {
    GuardPoolTake([](uint32_t a) { return g_guest.at(a); }, [](uint32_t a, uint32_t v) { g_guest[a] = v; },
                  [](uint32_t, uint32_t, uint32_t) { ++g_reports; }, kPool, kBytes, kBlocks);
}

// The game's take (sub_821DE9D8): 0 when every chunk is full (it then makes one). A read outside the made-up memory ends the test, as it ended
// the player's game.
uint32_t Take() {
    Guard();
    uint32_t chunk = g_guest.at(kPool);
    while (chunk != 0 && g_guest.at(chunk + kPoolChunkFree) == 0) chunk = g_guest.at(chunk + kPoolChunkNext);
    if (chunk == 0) return 0;
    const uint32_t block = g_guest.at(chunk + kPoolChunkHead);
    --g_guest[chunk + kPoolChunkFree];
    g_guest[chunk + kPoolChunkHead] = g_guest.at(block);
    return block;
}

void GiveBack(uint32_t chunk, uint32_t block) {
    g_guest[block] = g_guest.at(chunk + kPoolChunkHead);
    g_guest[chunk + kPoolChunkHead] = block;
    ++g_guest[chunk + kPoolChunkFree];
}

void Start() {
    g_guest.clear();
    g_reports = 0;
    g_guest[kPool] = kChunk;
    Make(kChunk, kOther);
    Make(kOther, 0);
}

}  // namespace

int main() {
    Start();
    for (uint32_t i = 0; i < kBlocks; ++i) Expect(Take() == Block(kChunk, i), "a sound chunk is taken in order");
    GiveBack(kChunk, Block(kChunk, 2));
    GiveBack(kChunk, Block(kChunk, 0));
    Expect(Take() == Block(kChunk, 0) && Take() == Block(kChunk, 2) && Take() == Block(kOther, 0), "given back, taken again");
    Expect(g_reports == 0, "a sound pool is not reported");

    // The crash: a float's bits in a free block's first word.
    Start();
    g_guest[Block(kChunk, 1)] = 0x3E020B6Du;
    Expect(Take() == Block(kChunk, 0), "the block before the damage");
    Expect(Take() == Block(kChunk, 1), "the damaged block is handed out, its word is not followed");
    Expect(Take() == Block(kOther, 0), "then the next chunk");
    Expect(g_reports == 1, "reported once");
    GiveBack(kChunk, Block(kChunk, 1));
    Expect(Take() == Block(kChunk, 1), "the cut chunk takes blocks back");
    Expect(Take() == Block(kOther, 1) && g_reports == 1, "and is sound again");

    // The head already bad (written over before the guard saw it).
    Start();
    g_guest[kChunk + kPoolChunkHead] = 0x3E020B6Du;
    Expect(Take() == Block(kOther, 0), "a bad head: the chunk is left, the next one serves");
    Expect(g_reports == 1 && g_guest[kChunk + kPoolChunkFree] == 0, "the bad chunk is full now");

    // Words that are numbers of the chunk and still no block of it, and a list that ends too soon.
    for (const uint32_t word : {kChunk + 4, Block(kChunk, 1) + 4, Block(kChunk, kBlocks), Block(kOther, 0), 0u}) {
        Start();
        g_guest[Block(kChunk, 0)] = word;
        Expect(Take() == Block(kChunk, 0) && Take() == Block(kOther, 0) && g_reports == 1, "a word that is no block of the chunk");
    }

    // The last free block's word is 0 in a sound list.
    Start();
    for (uint32_t i = 0; i + 1 < kBlocks; ++i) Take();
    g_guest[Block(kChunk, kBlocks - 1)] = 0xDDDDDDDDu;
    Expect(Take() == Block(kChunk, kBlocks - 1) && g_reports == 1, "a written last block");
    GiveBack(kChunk, Block(kChunk, 0));
    Expect(Take() == Block(kChunk, 0) && g_reports == 1, "no damage is left behind");

    if (g_failures != 0) return 1;
    std::printf("small_pool_guard: all checks passed\n");
    return 0;
}
