// 21st, 22nd, 23rd and 31st.
//
// The game writes a place as the texts rank1..rank3 ("1st") or as the number and the text
// "th": enough for its 16 players. The player list does it in sub_822855D8, the standings
// after a race in sub_82674FF8, which picks "st", "nd", "rd" or "th" itself.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <cctype>
#include <cstring>

#include "larecomp_guest.h"

REX_EXTERN(rex_sub_82218310);  // (string table, key) -> text

namespace {

constexpr uint32_t kStringTable = 0x8286D7FCu;
constexpr uint32_t kRankKeys[] = {0x82030950u, 0x82030948u, 0x82030940u};   // "rank1", "rank2", "rank3"
constexpr uint32_t kSuffixes[] = {0x820A68C0u, 0x820A68C4u, 0x820A68C8u};   // "st", "nd", "rd"

uint32_t Rd32(uint32_t a) {
    uint32_t v;
    std::memcpy(&v, larecomp::guest::Membase() + a, 4);
    return __builtin_bswap32(v);
}

// 0, 1, 2 for a place past 20 that ends like 1st, 2nd, 3rd; -1 for the others.
int Ending(int32_t place) {
    const int32_t last = place % 10;
    return place > 20 && last >= 1 && last <= 3 ? last - 1 : -1;
}

}  // namespace

// 0x82285A38 in sub_822855D8: r3 = the text "th", the place is at r27+44. The ending comes
// out of the rank text, where that is the English one: other languages end 1 and 21 differently.
void PlaceSuffix_82285A38(PPCRegister& r3, PPCRegister& r27) {
    const int ending = Ending(int32_t(Rd32(r27.u32 + 44)));
    if (ending < 0) return;
    const uint32_t text = larecomp::guest::Call<uint32_t>(rex_sub_82218310, Rd32(kStringTable), kRankKeys[ending]);
    if (!text) return;
    const uint8_t* b = larecomp::guest::Membase();
    const char* rank = reinterpret_cast<const char*>(b + text);
    const char* suffix = reinterpret_cast<const char*>(b + kSuffixes[ending]);
    if (rank[0] == '1' + ending && std::tolower(uint8_t(rank[1])) == suffix[0] &&
        std::tolower(uint8_t(rank[2])) == suffix[1] && !rank[3])
        r3.u64 = text + 1;
}

// 0x82675174 in sub_82674FF8: r4 = the ending picked for place r25.
void PlaceSuffix_82675174(PPCRegister& r4, PPCRegister& r25) {
    const int ending = Ending(r25.s32);
    if (ending >= 0) r4.u64 = kSuffixes[ending];
}

#else
#include <rex/ppc/context.h>
void PlaceSuffix_82285A38(PPCRegister&, PPCRegister&) {}
void PlaceSuffix_82675174(PPCRegister&, PPCRegister&) {}
#endif
