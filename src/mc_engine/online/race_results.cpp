// The results of an online race with more than 16 racers.
//
// How the game does it (IDB): the Local_RESULTS menu (tune/ui/raceovermenu.sc.xml) has 16
// rows, one <include> of RaceResult.sc each, that show the texts RO_RACER_0..15 and
// RO_TIME_0..15 eight at a time. sub_826C9B78 sorts every racer of the race, takes a row
// per racer until there are no more rows, and has sub_826C8C58 write the racer's name and
// time into the two texts of its place. Racers past the 16th place were left out, also when
// one of them was the player.
//
// Here the last include is made 16 times, so that there is a row per racer. The string
// table has no texts for those places. The game makes a buffer of its own for a key the
// table lacks (sub_82217CA0, 132 bytes, "!!KEY!!") and shows what is in it, so what
// sub_826C8C58 writes for RO_RACER_16 and on goes into that buffer. The movie that shows
// them, pause.xsf, has 88 menu elements.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "larecomp_guest.h"
#include "larecomp_log.h"

REX_EXTERN(__imp__rex_sub_822183B0);
REX_EXTERN(rex_sub_82218310);  // (string table, key) -> its text
REX_EXTERN(rex_sub_8268DA78);  // (state, name, look in the parents) -> its data {type, value}

namespace {

constexpr uint32_t kGameRows = 16, kRows = 31;
constexpr char kLastRowArg[] = "'RO_RACER_15','RO_TIME_15'";  // Local_RESULTS' 16th include
constexpr char kNameKey[] = "RO_RACER_", kTimeKey[] = "RO_TIME_";
constexpr uint32_t kTypeText = 5;

constexpr uint32_t kText = 128;  // what the game writes at most into such a buffer

// A block of guest memory: the two data names, then two keys per extra row.
constexpr uint32_t kKey = 16;
constexpr uint32_t kDataName1 = 0, kDataName2 = 16, kKeys = 32;
constexpr uint32_t kBlock = kKeys + (kRows - kGameRows) * 2 * kKey;
uint32_t g_block = 0;

uint32_t Rd32(uint32_t a) {
    uint32_t v;
    std::memcpy(&v, larecomp::guest::Membase() + a, 4);
    return __builtin_bswap32(v);
}
void Wr32(uint32_t a, uint32_t v) {
    v = __builtin_bswap32(v);
    std::memcpy(larecomp::guest::Membase() + a, &v, 4);
}

uint32_t KeyOf(uint32_t place, uint32_t column) {
    return g_block + kKeys + ((place - kGameRows) * 2 + column) * kKey;
}

bool EnsureBlock() {
    if (g_block) return true;
    auto* memory = larecomp::guest::AddressSpace();
    const uint32_t block = memory ? memory->SystemHeapAlloc(kBlock, 0x20) : 0;
    if (!block) return false;
    g_block = block;
    auto* const text = reinterpret_cast<char*>(larecomp::guest::Membase());
    std::strcpy(text + block + kDataName1, "fs_text1");
    std::strcpy(text + block + kDataName2, "fs_text2");
    for (uint32_t place = kGameRows; place < kRows; ++place) {
        std::snprintf(text + KeyOf(place, 0), kKey, "%s%u", kNameKey, place);
        std::snprintf(text + KeyOf(place, 1), kKey, "%s%u", kTimeKey, place);
    }
    return true;
}

// Is this the key of a place past the game's rows?
bool IsExtraKey(const char* key) {
    size_t prefix = sizeof kNameKey - 1;
    if (std::strncmp(key, kNameKey, prefix) != 0) {
        prefix = sizeof kTimeKey - 1;
        if (std::strncmp(key, kTimeKey, prefix) != 0) return false;
    }
    const uint32_t place = uint32_t(std::strtoul(key + prefix, nullptr, 10));
    return place >= kGameRows && place < kRows;
}

}  // namespace

// 0x826938B8 in the menu loader sub_82692440, after the attributes of an <include> were
// read: r26 = {src, arg, count} as text, r1+84 = the count as a number.
void RaceResults_826938B8(const PPCRegister& r1, PPCRegister& r26) {
    const uint8_t* b = larecomp::guest::Membase();
    const uint32_t arg = Rd32(r26.u32 + 4);
    if (!arg || std::strcmp(reinterpret_cast<const char*>(b + arg), kLastRowArg) != 0) return;
    Wr32(r1.u32 + 84, kRows - kGameRows + 1);
    LARECOMP_APP_INFO("[race-results] rows: {} -> {}", kGameRows, kRows);
}

// Before sub_826C9B78 fills a row: which row state, and for what place.
void RaceResults_Row(PPCRegister& row, PPCRegister& place) {
    if (place.u32 < kGameRows || place.u32 >= kRows || !EnsureBlock()) return;
    // Copies: Call clears the thread's registers before it reads its arguments.
    const uint32_t state = row.u32, at = place.u32;
    for (uint32_t column = 0; column < 2; ++column) {
        const uint32_t name = g_block + (column ? kDataName2 : kDataName1);
        const uint32_t data = larecomp::guest::Call<uint32_t>(rex_sub_8268DA78, state, name, 0u);
        if (!data) continue;
        Wr32(data, kTypeText);
        Wr32(data + 4, KeyOf(at, column));
    }
}

// (string table, key, text): writes a text of the table, as long as the text it has now.
extern "C" REX_FUNC(rex_sub_822183B0) {
    if (!IsExtraKey(reinterpret_cast<const char*>(base + ctx.r4.u32))) {
        __imp__rex_sub_822183B0(ctx, base);
        return;
    }
    // Copies: Call clears the thread's registers before it reads its arguments.
    const uint32_t table = ctx.r3.u32, key = ctx.r4.u32;
    const uint32_t buffer = larecomp::guest::Call<uint32_t>(rex_sub_82218310, table, key);
    if (!buffer || buffer == key) return;  // the table set to hand out its keys
    std::snprintf(reinterpret_cast<char*>(base + buffer), kText, "%s",
                  reinterpret_cast<const char*>(base + ctx.r5.u32));
}

#else
#include <rex/ppc/context.h>
void RaceResults_826938B8(const PPCRegister&, PPCRegister&) {}
void RaceResults_Row(PPCRegister&, PPCRegister&) {}
#endif
