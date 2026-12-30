// Wheel catalog past 255 rims.
//
// The catalog (the "rims" sections of tune/vehicle/wheel_models*.list) has no
// limit of its own: its arrays and the rim streaming tables are sized from the
// count. The limit is the car's choice of rim, one byte at CarConfig+0x844, and
// 0xFF there means "the car's own rim, by name" (sub_82390768 resolves it).
//
// The two bytes before it, +0x842 and +0x843, belong to no field: the field
// table (sub_82394388) skips them, the constructor zeroes them and all 401
// shipped configs hold zero. An index of 255 or more is kept there:
//
//   +0x842  high byte of the index
//   +0x843  kMark when +0x842 is in use
//   +0x844  low byte
//
// Without the mark the config reads exactly as the game wrote it, 0xFF by name
// included, so an index under 255 is stored the vanilla way. The config keeps
// its size, and the save holds it byte for byte.
//
// An index past the catalog is left by a wheel mod that is gone. The game gives
// every owned car in that state its own rim again as the save is loaded
// (sub_82390768), and that is logged. Any other reader of such an index is given
// a wheel the game has (rules::RimInCatalog).
//
// Every access to +0x844 goes through here: the five reads and the four calls
// of the setter (each truncates to a byte first) are midasm hooks; the setter,
// the config copy (which copies member by member and skips the two bytes) and
// the bitstream import/export are wrapped.
//
// The bitstream (other players, Rate My Ride) carries three bytes from +0x844
// and its layout stays: an extended rim goes out as 0xFF, so the receiver
// shows the car's own rim instead of an unrelated one. Rate My Ride also reads
// the player's own car back from such a stream (rim_own_ride.h).

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <set>
#include <string>
#include <utility>

#include "hooks_internal.h"
#include "../../larecomp_log.h"
#include "larecomp_guest.h"
#include "owned_cars.h"
#include "rim_own_ride.h"
#include "tis_rims_unlock.h"
#include "../modloader/mod_rules.h"
#include "../modloader/rim_shop.h"

REX_EXTERN(__imp__rex_sub_8269E340);  // mcGarage::InstallRimOnVehicle
REX_EXTERN(__imp__rex_sub_823934E8);  // copy the customization block: (dst, src)
REX_EXTERN(__imp__rex_sub_82395A50);  // customization from a bitstream: (block, stream)
REX_EXTERN(__imp__rex_sub_823955C8);  // customization to a bitstream: (block, stream)
REX_EXTERN(__imp__rex_sub_826B1C88);  // Rate My Ride's car on show: (menu, flag, own car or 0)

namespace {

using rim_index::kByName;
using rim_index::kHigh;
using rim_index::kLow;
using rim_index::kMark;
using rim_index::kMarkByte;
// Past any catalog, so the game's own "index >= count" test resolves by name.
constexpr uint32_t kByNameIndex = 0xFFFF;

uint32_t ReadIndex(uint8_t* base, uint32_t block) {
    const uint8_t low = base[block + kLow];
    if (base[block + kMarkByte] == kMark)
        return (uint32_t(base[block + kHigh]) << 8) | low;
    return low == kByName ? kByNameIndex : low;
}

void WriteIndex(uint8_t* base, uint32_t block, uint32_t index) {
    const bool extended = index >= kByName && index < kByNameIndex;
    base[block + kHigh] = extended ? uint8_t(index >> 8) : 0;
    base[block + kMarkByte] = extended ? kMark : 0;
    base[block + kLow] = index == kByNameIndex ? kByName : uint8_t(index);
}

constexpr uint32_t kBlockInConfig = 0x40;

// The block of the player's car while Rate My Ride builds its own copy of it, else 0.
thread_local uint32_t t_own_ride = 0;

// The vehicle catalog: its wheel names are an array of string pointers at +40
// with a u16 count at +44. A car's name is at CarConfig+8109.
constexpr uint32_t kCatalogPtr = 0x828CD0F8u;
constexpr uint32_t kCatalogRimNames = 40;
constexpr uint32_t kCatalogRimCount = 44;
constexpr uint32_t kConfigName = 8109;
constexpr size_t kCarNameLength = 32;
constexpr size_t kWheelNameLength = 100;

bool GuestPointer(uint32_t address) { return address >= 0x10000u && address < 0xF0000000u; }

std::string_view GuestText(const uint8_t* base, uint32_t address, size_t longest) {
    if (!GuestPointer(address)) return {};
    const char* text = reinterpret_cast<const char*>(base + address);
    return std::string_view(text, std::find(text, text + longest, '\0') - text);
}

std::string CarName(const uint8_t* base, uint32_t config) {
    return std::string(GuestText(base, config + kConfigName, kCarNameLength));
}

// The index a reader of the config at `block` is given. One past the catalog
// becomes a wheel the game has; the config is left as it is.
uint32_t ShownIndex(uint8_t* base, uint32_t block) {
    const uint32_t index = ReadIndex(base, block);
    const uint32_t catalog = ReadGuestU32(base, kCatalogPtr);
    if (!GuestPointer(catalog)) return index;
    const uint32_t names = ReadGuestU32(base, catalog + kCatalogRimNames);
    const uint32_t count = (uint32_t(base[catalog + kCatalogRimCount]) << 8) |
                           base[catalog + kCatalogRimCount + 1];
    if (index < count || !GuestPointer(names)) return index;
    const auto name_at = [&](uint32_t i) {
        return GuestText(base, ReadGuestU32(base, names + i * 4), kWheelNameLength);
    };
    const std::string car = CarName(base, block - kBlockInConfig);
    const uint32_t shown = mc::modloader::rules::RimInCatalog(index, count, car, name_at);
    // A car asking for its own wheel by name is the game's doing, not a loss.
    if (index != kByNameIndex && shown != index) {
        static std::mutex mutex;
        static std::set<std::pair<std::string, uint32_t>> said;
        const std::lock_guard lock(mutex);
        if (said.emplace(car, index).second) {
            LARECOMP_APP_WARN("[mods] wheel {} of {} is not installed (the catalog has {}), "
                              "showing {}", index, car, count, name_at(shown));
        }
    }
    return shown;
}

}  // namespace

// ── Reads. Each runs after (or in place of) the game's lbz. ──

// sub_82353568, rim streaming request: byte read from r29+0x844 into r11, r29 = config.
void RimIndex_823535AC(PPCRegister& r11, PPCRegister& r29) {
    r11.u64 = ShownIndex(larecomp::guest::Membase(), r29.u32 + kBlockInConfig);
}

// sub_82390768, the range check: byte read from r31+0x844 into r10, r31 = config.
void RimIndex_82390784(PPCRegister& r10, PPCRegister& r31) {
    uint8_t* base = larecomp::guest::Membase();
    r10.u64 = ReadIndex(base, r31.u32 + kBlockInConfig);
    const uint32_t catalog = ReadGuestU32(base, kCatalogPtr);
    if (r10.u32 == kByNameIndex || !GuestPointer(catalog)) return;
    const uint32_t count = (uint32_t(base[catalog + kCatalogRimCount]) << 8) |
                           base[catalog + kCatalogRimCount + 1];
    if (r10.u32 >= count) {
        LARECOMP_APP_WARN("[mods] wheel {} of {} is not installed (the catalog has {}), the car "
                          "gets its own wheel back", r10.u32, CarName(base, r31.u32), count);
    }
}

// sub_8269A5F0, "is it already on the car": byte read from r10+0x844 into r10 overwrites its
// own base; r3 already holds config+0x40.
void RimIndex_8269A630(PPCRegister& r10, PPCRegister& r3) {
    r10.u64 = ShownIndex(larecomp::guest::Membase(), r3.u32);
}

// sub_826A49F8, the TIS Modular rims unlock check: comparison of r3 with 0 at
// 0x826A4A54 after reading career stat tREW[1]. Answer unlocked without
// writing tREW[1] into the save.
void TisRimsUnlock_826A4A54(PPCRegister& r3) {
    r3.u64 = mcla::hooks::TisRimsUnlockStatValue(r3.u32);
}

// sub_826A49F8, the menu's current value: byte read from r31+0x804 into r9, r31 = block.
void RimIndex_826A4A98(PPCRegister& r9, PPCRegister& r31) {
    r9.u64 = ShownIndex(larecomp::guest::Membase(), r31.u32);
}

// sub_826A77D8, the rim list's cursor: byte read from r31+0x844 into r31 replaced whole.
bool RimIndex_826A7840(PPCRegister& r31) {
    r31.u64 = ShownIndex(larecomp::guest::Membase(), r31.u32 + kBlockInConfig);
    return true;
}

// ── The setter's callers: put back the bits high bit mask in r4 dropped. ──

void RimSet_8238FA80(PPCRegister& r4, PPCRegister& r31) { r4.u64 = r31.u32; }
void RimSet_8269A64C(PPCRegister& r4, PPCRegister& r11) { r4.u64 = r11.u32; }
void RimSet_8269AD14(PPCRegister& r4, PPCRegister& r11) { r4.u64 = r11.u32; }
void RimSet_8269E384(PPCRegister& r4, PPCRegister& r29) { r4.u64 = r29.u32; }

// The setter: (block, index). It also raises the block's "wheel changed" bit.
extern "C" REX_FUNC(rex_sub_82391E18) {
    const uint32_t block = ctx.r3.u32;
    WriteIndex(base, block, ctx.r4.u32 & 0xFFFF);
    constexpr uint32_t kChanged = 2064;
    WriteGuestU32(base, block + kChanged, ReadGuestU32(base, block + kChanged) | 4);
}

extern "C" REX_FUNC(rex_sub_823934E8) {
    const uint32_t dst = ctx.r3.u32;
    const uint32_t src = ctx.r4.u32;
    __imp__rex_sub_823934E8(ctx, base);
    base[dst + kHigh] = base[src + kHigh];
    base[dst + kMarkByte] = base[src + kMarkByte];
}

// An imported car replaces the rim byte, so whatever the config held in the two
// spare bytes belongs to its previous rim.
extern "C" REX_FUNC(rex_sub_82395A50) {
    const uint32_t block = ctx.r3.u32;
    __imp__rex_sub_82395A50(ctx, base);
    base[block + kHigh] = 0;
    base[block + kMarkByte] = 0;
    if (t_own_ride) rim_index::KeepOwnRim(base + block, base + t_own_ride);
}

extern "C" REX_FUNC(rex_sub_826B1C88) {
    const uint32_t own = ctx.r5.u32;
    t_own_ride = own ? own + kBlockInConfig : 0;
    __imp__rex_sub_826B1C88(ctx, base);
    t_own_ride = 0;
}

extern "C" REX_FUNC(rex_sub_823955C8) {
    const uint32_t block = ctx.r3.u32;
    const uint8_t low = base[block + kLow];
    const bool extended = base[block + kMarkByte] == kMark;
    if (extended) base[block + kLow] = kByName;
    __imp__rex_sub_823955C8(ctx, base);
    if (extended) base[block + kLow] = low;
}
// The garage movie draws a list from `_global.menu.elements`, 70 of them
// (see showroom.cpp). A mod's wheel brand may be longer, and the shop calls
// this for every wheel the cursor lands on, from the first one the list opens
// on.
extern "C" REX_FUNC(rex_sub_8269E340) {
    __imp__rex_sub_8269E340(ctx, base);
    constexpr uint32_t kMovieRows = 70;
    const uint32_t rows = larecomp::rim_shop::Rows();
    if (rows <= kMovieRows) return;
    const uint64_t result = ctx.r3.u64;
    ShowroomGrowMenuElements(ctx, base, "GARAGEMOVIE", rows);
    ctx.r3.u64 = result;
}
#endif  // REXGLUE_HAS_XEO3_TARGET
