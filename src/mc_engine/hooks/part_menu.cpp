// The garage's part list holds ten lines instead of six.
//
// The game caps a car's part list twice:
//
// - The rows. PartMenu in tune/ui/garage/Main.sc.xml is built from
//   `<include src="elements/PartType.sc" count="6">`. The listing
//   (sub_826A92E0) takes a row per entry of the car's Parts.gtun section with
//   sub_8268DB80 and writes through the pointer without checking it, so a
//   seventh entry is a read of address 0. The count of this one include is
//   raised from ShowroomRows_8269381C (showroom.cpp). Ten is where the rows'
//   data ends: the listing keeps each row's brand at garage+20268 + 96 * row,
//   and an eleventh row would write into the title buffer at garage+21148. It is
//   also every variant index the part table has (0..9).
//
// - The purchases. A car remembers the parts bought for it as a bit per variant;
//   sub_8238F838 gives the number of bits of a category, 6 for the body part
//   categories, each of which owns a whole byte of the record. Raised to 8: the
//   two spare bits of that byte, so a save keeps its layout and a game without
//   this hook reads it unchanged. Variants 8 and 9 are still not remembered
//   (sub_823900E0 refuses them), so a list line that selects one should be free.
//   The test of a bit (sub_823901C0) has no such check: past the category's last
//   bit it answers with the next category's. Rims have 150 bits, so a wheel added
//   by a mod was free or not by the tires and dimensions the player had bought.
//   Now what cannot be remembered is not bought.
//
// And the list's scrollbar ends short of its rows. The part panel of
// garage.xsf is taller by `big_interline`, the maker's picture under the
// selected row (SetTemplate_garage: height = list_interline * tempListMax +
// big_interline + ...), while ShowScrollbar sizes the bar for the rows alone:
// scroll_body._yscale = list_interline * tempListMax - 20, with scroll_bottom
// and scroll_cursor placed from it. PartMenu_ScrollTick adds the picture's
// height to the three, only where the body still holds the script's own value.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/call.h>
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>

#include <cctype>
#include <cmath>
#include <cstdint>

#include "hooks_internal.h"
#include "larecomp_log.h"
#include "larecomp_guest.h"
#include "mc_engine/menus/swf_dom.h"
#include "mc_engine/menus/swf_import.h"
#include "part_menu.h"
#include "../modloader/mod_rules.h"

REX_EXTERN(__imp__rex_sub_8238F838);  // purchase bits of a part category
REX_EXTERN(__imp__rex_sub_823901C0);  // is a part bought: (record, category, variant)
REX_EXTERN(__imp__rex_sub_825EE1C8);  // (swfCONTEXT, name, float*): a _global number

namespace {

constexpr char kPartTemplate[] = "elements/parttype.sc";
constexpr int32_t kGameRows = 6;  // PartMenu's own count; the file's other use of the template asks for 16
constexpr uint32_t kGameBits = 6, kBits = 8;

bool SrcIs(const uint8_t* b, uint32_t at, const char* want) {
    const char* src = reinterpret_cast<const char*>(b + at);
    size_t i = 0;
    for (; want[i]; ++i) {
        char c = src[i];
        if (c == '\\') c = '/';
        if (std::tolower(static_cast<unsigned char>(c)) != want[i]) return false;
    }
    return src[i] == '\0';
}

constexpr char kGarageMovie[] = "GARAGEMOVIE";
constexpr int kClipLevels = 3;  // how deep under the movie's root the menu clip is looked for

enum { kInterline, kRowsShown, kPicture, kNumGlobals };
constexpr const char* kGlobalNames[kNumGlobals] = {"list_interline", "tempListMax",
                                                   "big_interline"};

bool ReadGlobals(uint8_t* base, uint32_t ctx, float out[kNumGlobals]) {
    namespace swf = larecomp::swf;
    static uint32_t s_names[kNumGlobals] = {};
    static uint32_t s_out = 0;
    if (!s_out) {
        for (int i = 0; i < kNumGlobals; ++i) s_names[i] = swf::GuestString(kGlobalNames[i]);
        s_out = swf::GuestScratch(4);
    }
    if (!s_out) return false;
    for (int i = 0; i < kNumGlobals; ++i) {
        if (!s_names[i] ||
            !larecomp::guest::Call<uint32_t>(__imp__rex_sub_825EE1C8, ctx, s_names[i], s_out))
            return false;
        out[i] = ReadGuestF32(base, s_out);
    }
    return true;
}

}  // namespace

bool PartMenu_RaiseIncludeCount(uint8_t* b, uint32_t src_addr, uint32_t count_addr) {
    if (!b || static_cast<int32_t>(ReadGuestU32(b, count_addr)) != kGameRows ||
        !SrcIs(b, src_addr, kPartTemplate))
        return false;
    WriteGuestU32(b, count_addr, part_menu::kRows);
    LARECOMP_APP_INFO("[part-menu] list rows: {} -> {}", kGameRows, part_menu::kRows);
    return true;
}

void PartMenu_ScrollTick(uint8_t* base) {
    namespace swf = larecomp::swf;
    swf::Movie movie;
    if (!swf::FindMovie(base, kGarageMovie, movie) || !movie.enabled) return;
    const uint32_t menu =
        swf::FindParentOf(base, movie.root, "scroll_icon", "vs_brands", kClipLevels);
    if (!menu) return;
    // The maker's picture is shown by the part panel alone.
    const uint32_t picture = swf::FindChild(base, menu, "vs_brands");
    if (!picture || swf::GetAlpha(base, picture) == 0) return;
    const uint32_t icon = swf::FindChild(base, menu, "scroll_icon");
    const uint32_t body = swf::FindChild(base, icon, "scroll_body");
    const uint32_t bottom = swf::FindChild(base, icon, "scroll_bottom");
    const uint32_t cursor = swf::FindChild(base, icon, "scroll_cursor");
    if (!body || !bottom || !cursor) return;
    float g[kNumGlobals];
    if (!ReadGlobals(base, movie.ctx, g)) return;
    const float rows = g[kInterline] * g[kRowsShown] - 20.0f;  // ShowScrollbar's own length
    const float held = swf::GetYScale(base, body);
    if (rows <= 0.0f || g[kPicture] <= 0.0f || std::fabs(held - rows) > 0.5f) return;
    const float full = rows + g[kPicture];
    swf::SetYScale(base, body, full);
    swf::SetY(base, bottom, full);
    swf::SetY(base, cursor, swf::GetY(base, cursor) * full / rows);
    static bool s_logged = false;
    if (!s_logged) {
        s_logged = true;
        LARECOMP_APP_INFO("[part-menu] scrollbar length: {:.0f} -> {:.0f}", rows, full);
    }
}

extern "C" REX_FUNC(rex_sub_8238F838) {
    __imp__rex_sub_8238F838(ctx, base);
    if (ctx.r3.u32 == kGameBits) ctx.r3.u64 = kBits;
}

extern "C" REX_FUNC(rex_sub_823901C0) {
    const int32_t bits = larecomp::guest::Call<int32_t>(rex_sub_8238F838, ctx.r3.u32, ctx.r4.u32);
    if (!mc::modloader::rules::HasPurchaseBit(ctx.r5.s32, bits)) {
        ctx.r3.u64 = 0;
        return;
    }
    __imp__rex_sub_823901C0(ctx, base);
}

#endif  // REXGLUE_HAS_XEO3_TARGET
