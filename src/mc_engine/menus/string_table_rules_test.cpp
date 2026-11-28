// Checks string_table_rules.h without the game (exit 0 = passed):
//   cmake --build <build dir> --target larecomp_string_table_rules_test, then run
//   <build dir>/larecomp_string_table_rules_test.
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "string_table_rules.h"

namespace {

int g_failed = 0;
int g_checked = 0;

#define CHECK(x)                                             \
    do {                                                     \
        ++g_checked;                                         \
        if (!(x)) {                                          \
            ++g_failed;                                      \
            std::printf("FAIL line %d: %s\n", __LINE__, #x); \
        }                                                    \
    } while (0)

}  // namespace

int main() {
    using namespace mc::strings::rules;

    CHECK(HasSizeTag("<D>128</D>"));
    CHECK(HasSizeTag("Rank <D>8</D> of <D>total</D>"));
    CHECK(!HasSizeTag("Race <D>A</D>"));
    CHECK(!HasSizeTag("<D>0</D>"));
    CHECK(!HasSizeTag("no tags"));

    std::vector<std::string> names;
    CHECK(!TagNames("<D>open", names));
    CHECK(TagNames("<D>B</D> and <D>a</D>", names) && names.size() == 2 && names[0] == "a" && names[1] == "b");

    CHECK(CheckReplacement("Race <D>A</D> of <D>B</D>", "Corrida <D>a</D> de <D>B</D>") == Verdict::kOk);
    CHECK(CheckReplacement("Race <D>A</D>", "Corrida <D>C</D>") == Verdict::kTags);
    CHECK(CheckReplacement("Race <D>A</D>", "Corrida") == Verdict::kTags);
    CHECK(CheckReplacement("plain", "com <D>A</D>") == Verdict::kTags);
    CHECK(CheckReplacement("<D>12</D>", "x") == Verdict::kSizeOriginal);
    CHECK(CheckReplacement("%s has %s", "%s tem") == Verdict::kPrintf);
    CHECK(CheckReplacement("%s has %s", "%s tem %s") == Verdict::kOk);
    CHECK(CheckReplacement("plain", "com %s") == Verdict::kPrintf);
    CHECK(CheckReplacement("25% DAMAGE", "25% DE DANO") == Verdict::kOk);
    CHECK(CheckReplacement("25% DAMAGE", "25% de dano") == Verdict::kOk);
    CHECK(CheckReplacement("100%", "100 %") == Verdict::kOk);
    CHECK(PrintfSpecs("%02d:%.1f %% %lu") == "dfu");
    CHECK(CheckReplacement("a", std::string(1023, 'x')) == Verdict::kOk);
    CHECK(CheckReplacement("a", std::string(1024, 'x')) == Verdict::kTooLong);
    CHECK(CheckReplacement("a", "\xC3") == Verdict::kNotUtf8);

    CHECK(ClampUtf8Len("a\xC3\xA9", 2) == 1);
    CHECK(ClampUtf8Len("a\xC3\xA9", 3) == 3);
    CHECK(ClampUtf8Len("abc", 131) == 3);

    CHECK(!GrowthAllowedLive(true, 5, 6, SIZE_MAX));
    CHECK(GrowthAllowedLive(true, 5, 5, SIZE_MAX));
    CHECK(GrowthAllowedLive(false, 5, 600, SIZE_MAX));
    CHECK(!GrowthAllowedLive(false, 5, 132, 131));
    CHECK(GrowthAllowedLive(false, 5, 131, 131));

    // A fake guest: a table of 3 buckets with two nodes chained in one of them, and a cache.
    std::vector<uint8_t> memory(1 << 20, 0);
    uint8_t* base = memory.data();
    const uint32_t map = 0x1000, array = 0x1100, n1 = 0x1200, n2 = 0x1220, n3 = 0x1240;
    WriteBE32(base, map + 0, 3);
    WriteBE32(base, map + 4, array);
    WriteBE32(base, array + 4, n1);  // bucket 1
    WriteBE32(base, array + 8, n3);  // bucket 2
    const auto node = [&](uint32_t at, uint32_t hash, uint32_t value, uint32_t next) {
        WriteBE32(base, at + 0, hash);
        WriteBE32(base, at + 4, value);
        WriteBE32(base, at + 8, next);
    };
    node(n1, 4, 0xA000, n2);
    node(n2, 7, 0xB000, 0);
    node(n3, 5, 0xC000, 0);
    std::map<uint32_t, uint32_t> seen;
    ForEachTableEntry(base, map, [&](uint32_t hash, uint32_t entry) { seen[hash] = entry; });
    CHECK(seen.size() == 3 && seen[4] == 0xA000 && seen[7] == 0xB000 && seen[5] == 0xC000);
    CHECK(TableEntry(base, map, 4) == 0xA000);
    CHECK(TableEntry(base, map, 7) == 0xB000);
    CHECK(TableEntry(base, map, 5) == 0xC000);
    CHECK(TableEntry(base, map, 8) == 0);

    const uint32_t mgr = 0x2000, cache = 0x2100, c1 = 0x2200;
    WriteBE32(base, mgr + 16, cache);
    base[mgr + 20] = 0;
    base[mgr + 21] = 2;
    WriteBE32(base, cache + 4, c1);
    node(c1, 9, 0xD000, 0);
    CHECK(CacheValue(base, mgr, 9) == 0xD000);
    CHECK(CacheValue(base, mgr, 11) == 0);

    CHECK(KeyHash("ABC") == KeyHash("abc"));

    std::printf("%d checks, %d failed\n", g_checked, g_failed);
    return g_failed ? 1 : 0;
}
