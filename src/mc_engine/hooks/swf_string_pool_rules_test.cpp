// The text pool of the game's UI movies (swf_string_pool_rules.h), against a model of the game's own code: the free list
// as the pool's setup leaves it (sub_821F10E0), the reader of a text (sub_825EFA10) and the give-back of one block
// (sub_825EFE90). No game and no SDK. Exit 0 = passed.

#include <cstdio>
#include <string>
#include <vector>

#include "swf_string_pool_rules.h"

using namespace larecomp::swf_pool;

namespace {

int g_failed = 0;
#define CHECK(condition)                                                        \
  do {                                                                          \
    if (!(condition)) {                                                         \
      ++g_failed;                                                               \
      std::printf("FAIL line %d: %s\n", __LINE__, #condition);                  \
    }                                                                           \
  } while (0)

constexpr uint32_t kPool = 0x100;
constexpr uint32_t kEmpty = 0x200;
constexpr uint32_t kSource = 0x300;
constexpr uint32_t kBlocksAt = 0x1000;

struct Guest {
  std::vector<uint8_t> memory = std::vector<uint8_t>(0x200000, 0);
  uint32_t next_chunk = 0x100000;
  Book book;
  uint32_t limit = kMostBlocks;
  int grown = 0;
  uint8_t* base = memory.data();

  explicit Guest(uint16_t blocks) {
    Store16(base, kPool + kCapacity, blocks);
    Store16(base, kPool + kFree, blocks);
    Store32(base, kPool + kHead, blocks ? kBlocksAt : 0);
    for (uint32_t i = 0; i + 1 < blocks; ++i) Store32(base, kBlocksAt + i * 16, kBlocksAt + (i + 1) * 16);
  }

  uint32_t Make(const std::string& text) {
    std::memcpy(base + kSource, text.c_str(), text.size() + 1);
    return MakeText(base, kPool, kSource, book, kEmpty, [&] {
      const uint32_t count = GrowBy(Blocks(base, kPool, book), limit);
      if (!count) return false;
      AddBlocks(base, kPool, book, next_chunk, count);
      next_chunk += count * kBlockBytes;
      ++grown;
      return true;
    });
  }

  std::string Read(uint32_t block) const {
    std::string out;
    while (block) {
      char part[kTextBytes + 1] = {};
      std::memcpy(part, base + block, kTextBytes);
      out += part;
      block = Load32(base, block + kNext);
    }
    return out;
  }

  // What sub_825EFEC0 and sub_825EFE90 do for a whole text.
  void GiveBack(uint32_t block) {
    if (!block || block == kEmpty) return;
    GiveBack(Load32(base, block + kNext));
    Store32(base, block, Load32(base, kPool + kHead));
    Store32(base, kPool + kHead, block);
    Store16(base, kPool + kFree, uint16_t(Load16(base, kPool + kFree) + 1));
  }

  uint32_t Used() const { return InUse(base, kPool, book); }
};

}  // namespace

int main() {
  // A text takes a block per 12 characters, and one more for none or for a full last one, as the game counts them.
  for (const size_t length : {0u, 1u, 11u, 12u, 13u, 24u, 100u}) {
    Guest g(64);
    const std::string text(length, 'a');
    const uint32_t made = g.Make(text);
    CHECK(g.Read(made) == text);
    CHECK(g.Used() == length / 12 + 1);
    CHECK(g.book.highest == length / 12 + 1);
    g.GiveBack(made);
    CHECK(g.Used() == 0);
  }

  // A movie that keeps making texts and gives none back goes past what it was made with: every text is still whole.
  {
    Guest g(833);
    std::vector<uint32_t> made;
    for (int i = 0; i < 5000; ++i) made.push_back(g.Make("player number " + std::to_string(i)));
    CHECK(g.book.cut == 0);
    CHECK(g.Used() == 10000);
    CHECK(g.book.highest == 10000);
    CHECK(g.grown == 9);
    bool whole = true;
    for (int i = 0; i < 5000; ++i) whole = whole && g.Read(made[i]) == "player number " + std::to_string(i);
    CHECK(whole);
    for (const uint32_t text : made) g.GiveBack(text);
    CHECK(g.Used() == 0);
    CHECK(g.Read(g.Make("after")) == "after");
  }

  // At the limit a text is cut to what fits, then left empty; the block it gets then is never put in the pool.
  {
    Guest g(2);
    g.limit = 2;
    const uint32_t cut = g.Make("abcdefghijklmnopqrstuvwxyz0123456789");
    CHECK(g.Read(cut) == "abcdefghijklmnopqrstuvwx");
    CHECK(g.book.cut == 1);
    const uint32_t none = g.Make("more");
    CHECK(none == kEmpty);
    CHECK(g.Read(none) == "");
    CHECK(g.book.cut == 2);
    CHECK(g.Used() == 2);
    g.GiveBack(none);
    CHECK(g.Used() == 2);
    g.GiveBack(cut);
    CHECK(g.Used() == 0);
    CHECK(g.Read(g.Make("again")) == "again");
  }

  // The limit holds, and the pool never holds more than its 16-bit count can say.
  CHECK(GrowBy(833, kMostBlocks) == kGrowBlocks);
  CHECK(GrowBy(kMostBlocks - 5, kMostBlocks) == 5);
  CHECK(GrowBy(kMostBlocks, kMostBlocks) == 0);
  CHECK(GrowBy(kMostBlocks, 0x7FFFFFFF) == 0);
  CHECK(GrowBy(900, 833) == 0);
  {
    Guest g(833);
    for (uint32_t i = 0; i < kMostBlocks + 100u; ++i) g.Make("x");
    CHECK(g.Used() == kMostBlocks);
    CHECK(g.book.cut == 100);
  }

  // No pool at all (no movie is current): an empty text, not a read of address zero.
  {
    Guest g(4);
    std::memcpy(g.base + kSource, "text", 5);
    CHECK(MakeText(g.base, 0, kSource, g.book, kEmpty, [] { return true; }) == kEmpty);
  }

  std::printf(g_failed ? "%d check(s) failed\n" : "passed\n", g_failed);
  return g_failed ? 1 : 0;
}
