// Checks song_stats.h without the game (exit 0 = passed):
//   cmake --build <build dir> --target larecomp_song_stats_test, then run
//   <build dir>/larecomp_song_stats_test.

#include "song_stats.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace ss = larecomp::song_stats;

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    std::printf("FAILED: %s\n", what);
}

struct Entry {
    const char* tag;
    uint32_t sub;
    uint32_t value;
};

// Every byte behind the block must survive, so it has a guard of 0xEE.
std::vector<uint8_t> Block(const std::vector<Entry>& entries) {
    std::vector<uint8_t> b(ss::kBlockSize + 32, 0);
    std::memset(b.data(), 0xAB, ss::kCountOffset);
    std::memset(b.data() + ss::kBlockSize, 0xEE, 32);
    ss::WriteBe32(b.data() + ss::kCountOffset, uint32_t(entries.size()));
    uint8_t* p = b.data() + ss::kEntriesOffset;
    for (const Entry& e : entries) {
        std::memcpy(p, e.tag, 4);
        ss::WriteBe32(p + 4, e.sub);
        p[8] = 0x29;
        ss::WriteBe32(p + 12, e.value);
        p += ss::kEntrySize;
    }
    return b;
}

void TestSongsGoTheRestStays() {
    std::vector<uint8_t> b = Block({{"gWIN", 0, 41}, {"tMTC", 0, 9}, {"tMTP", 0, 7}, {"tMTP", 2440, 1}, {"tTFL", 0, 1}});
    const std::vector<uint8_t> want = Block({{"gWIN", 0, 41}, {"tMTC", 0, 9}, {"tTFL", 0, 1}});
    Check(ss::DropSongEntries(b.data(), ss::kBlockSize) == 2, "two song entries dropped");
    Check(b == want, "the others keep order and bytes, the tail is clear, the total of all songs stays");
    Check(ss::DropSongEntries(b.data(), ss::kBlockSize) == 0, "a second pass finds none");
    Check(b == want, "a second pass changes nothing");
}

void TestFullList() {
    std::vector<Entry> all, rest;
    for (uint32_t i = 0; i < 60; ++i) all.push_back({"gAAA", i, i}), rest.push_back({"gAAA", i, i});
    for (uint32_t i = 0; i < 866; ++i) all.push_back({"tMTP", i, 1});
    for (uint32_t i = 0; i < 74; ++i) all.push_back({"xAAA", i, i}), rest.push_back({"xAAA", i, i});
    std::vector<uint8_t> b = Block(all);
    Check(ss::ReadBe32(b.data() + ss::kCountOffset) == ss::kMaxEntries, "the list is full");
    Check(ss::DropSongEntries(b.data(), ss::kBlockSize) == 866, "866 dropped");
    Check(b == Block(rest), "134 are left");
}

void TestOnlySongsAndNone() {
    std::vector<uint8_t> only = Block({{"tMTP", 1, 1}, {"tMTP", 2, 1}});
    Check(ss::DropSongEntries(only.data(), ss::kBlockSize) == 2, "only songs: all dropped");
    Check(only == Block({}), "only songs: an empty list");
    std::vector<uint8_t> none = Block({{"gWIN", 0, 1}});
    const std::vector<uint8_t> before = none;
    Check(ss::DropSongEntries(none.data(), ss::kBlockSize) == 0 && none == before, "no songs: untouched");
    std::vector<uint8_t> empty = Block({});
    Check(ss::DropSongEntries(empty.data(), ss::kBlockSize) == 0 && empty == Block({}), "empty: untouched");
}

void TestBadBlocks() {
    std::vector<uint8_t> b = Block({{"tMTP", 1, 1}});
    std::vector<uint8_t> before = b;
    Check(ss::DropSongEntries(b.data(), ss::kBlockSize - 1) == 0 && b == before, "too small: untouched");
    Check(ss::DropSongEntries(nullptr, ss::kBlockSize) == 0, "null");
    ss::WriteBe32(b.data() + ss::kCountOffset, ss::kMaxEntries + 1);
    before = b;
    Check(ss::DropSongEntries(b.data(), ss::kBlockSize) == 0 && b == before, "impossible count: untouched");
}

}  // namespace

int main() {
    TestSongsGoTheRestStays();
    TestFullList();
    TestOnlySongsAndNone();
    TestBadBlocks();
    std::printf("song_stats_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
