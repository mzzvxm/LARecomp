// The crew tag in front of a player's name in the game's own player lists.
//
// A list (`playerlist` in navsys.xsf and hud.xsf) has one sprite per row and column,
// slotsA.slotN for the name, and that sprite holds one text field, `slot`. The plate
// is two more children of the row's sprite, so the row's place and fade are its own:
//   - a shape: the rounded plate in the crew's color and the symbol, dark. A swfSHAPE
//     is plain data, a list of filled triangles (command 7 of sub_82608548, the one
//     every shape of the movies uses), and is built here in guest memory;
//   - a text field with the tag, a copy of the row's own (same font) whose default
//     text is the tag. An instance with no text of its own draws that (sub_82605B28).
// The text on the row says whose row it is, whatever moved the list. The name's field
// moves right to stand after its plate, and the plate stands where the name was.
//
// Widths come from the font's advances (font +20 per glyph, +24 the glyph of a
// character, in 1024ths of the size), the sum the game's measurestring makes.
// Without a crew list nothing is touched.

#include "crew_plates.h"

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "crew_client.h"
#include "larecomp_guest.h"
#include "mc_engine/core/logging.h"
#include "mc_engine/hooks/hooks_internal.h"
#include "mc_engine/menus/swf_dom.h"
#include "mc_engine/menus/swf_import.h"

REX_EXTERN(__imp__rex_sub_8223D648);  // the HUD manager's update: steps its movies
REX_EXTERN(__imp__rex_sub_825ED738);  // swfFILE: width of a string (size, font, string)

namespace larecomp::crew {
namespace {

constexpr uint32_t kShapeVtable = 0x820884E4u;
constexpr uint32_t kInstChar = 4, kInstText = 72;
constexpr uint32_t kTextString = 12, kTextVariable = 16, kTextFont = 28, kTextSize = 30;
constexpr uint32_t kTextBytes = 128;
constexpr uint16_t kPlateDepth = 0x7100, kTagDepth = 0x7101;

// The plate as built, in the movie's units. A list scales it.
constexpr float kHeight = 20.0f, kTagSize = 17.0f, kSymbolSize = 14.4f;
constexpr float kSymbolX = 3.4f, kTagX = 21.0f, kTagAloneX = 5.0f, kRightPad = 4.0f, kCorner = 3.0f;

struct Place {
    const char* movie;
    const char* mark;     // a child only the player list has, beside slotsE
    int rows;
    float height;         // of the plate
    float center;         // of a row, from its sprite's origin
    float room;           // for the name and the plate together; 0 = the list grows
};
constexpr Place kLists[] = {
    {"NAVSYSMOVIE", "connection_icons", 16, 21.0f, 15.4f, 282.0f},
    {"HUD", "requestList", 10, 15.0f, 12.9f, 0.0f},
};
constexpr float kGap = 7.0f;
constexpr size_t kMostLooks = 300;  // built in one run: guest memory is not given back

struct Crew {
    Look look;
    const Symbol* symbol = nullptr;
    float tag_x = kTagX;
    uint32_t shape = 0;
    float width = 0;                 // of the plate as built
    uint32_t text[2] = {}, file[2] = {};  // the letters, per list, and the movie they are for
};

// Game thread only.
std::shared_ptr<const List> g_list = std::make_shared<const List>();
std::unordered_map<std::string, Crew*> g_of_player;  // text on a row -> its crew, or none
std::deque<Crew> g_crews;

// Written by the game thread, read by whoever draws a character: a shape and two texts per look.
std::array<std::atomic<uint32_t>, 3 * kMostLooks> g_owned{};
std::atomic<size_t> g_owned_count{0};
std::atomic<uint32_t> g_owned_lo{~0u}, g_owned_hi{0};
int g_logged_pool[2] = {-1, -1};
bool g_drawn = false;  // a list had crews in this run: rows may hold plates, also to hide

uint16_t R16(const uint8_t* b, uint32_t a) { return uint16_t(b[a] << 8 | b[a + 1]); }
void W16(uint8_t* b, uint32_t a, uint32_t v) { b[a] = uint8_t(v >> 8); b[a + 1] = uint8_t(v); }
bool Plausible(uint32_t ea) { return ea >= 0x10000u && ea < 0xC0000000u; }

// The website's crews as they are now.
void Refresh() {
    std::shared_ptr<const List> now = Current();
    if (now == g_list) return;
    g_list = std::move(now);
    g_of_player.clear();
    g_drawn |= !g_list->players.empty();
}

// The crew of the player called `name`. One of the same look is used again, whatever the
// list's version: what was built for it is never freed, an instance may still hold it.
Crew* CrewOf(std::string name) {
    while (!name.empty() && name.back() == ' ') name.pop_back();
    if (name.empty() || g_list->players.empty()) return nullptr;
    if (g_of_player.size() > 4096) g_of_player.clear();
    const auto [it, added] = g_of_player.try_emplace(name, nullptr);
    if (!added) return it->second;
    const Look* look = g_list->Of(name);
    if (!look) return nullptr;
    for (Crew& crew : g_crews)
        if (crew.look == *look) return it->second = &crew;
    if (g_crews.size() >= kMostLooks) return nullptr;
    Crew& crew = g_crews.emplace_back();
    crew.look = *look;
    crew.symbol = FindSymbol(look->symbol);
    crew.tag_x = crew.symbol ? kTagX : kTagAloneX;
    return it->second = &crew;
}

void Own(uint32_t character, uint32_t bytes) {
    const size_t at = g_owned_count.load();
    if (at >= g_owned.size()) return;
    g_owned[at].store(character);
    g_owned_count.store(at + 1);
    if (character < g_owned_lo.load()) g_owned_lo.store(character);
    if (character + bytes > g_owned_hi.load()) g_owned_hi.store(character + bytes);
}

uint32_t Allocate(uint32_t bytes) {
    auto* space = larecomp::guest::AddressSpace();
    return space ? space->SystemHeapAlloc(bytes) : 0;
}

// The width of `text` in a movie's font, per unit of size.
float Advance(const uint8_t* b, uint32_t font, const char* text) {
    if (!Plausible(font) || b[font + 8] != 5) return 0;
    const uint32_t advances = ReadGuestU32(b, font + 20);
    float width = 0;
    for (const char* c = text; *c; ++c) {
        const uint8_t code = uint8_t(*c);
        width += Plausible(advances) && code < 0x80
                     ? ReadGuestF32(b, advances + 4 * b[font + 24 + code]) : 800.0f;
    }
    return width / 1024.0f;
}

// Whether the font has a sheet of letters drawn at `size` (sub_82603330). Without one the
// game draws the outlines (font +12), which these fonts do not carry: a null read.
bool HasSheet(const uint8_t* b, uint32_t font, uint16_t size) {
    if (!Plausible(font) || b[font + 8] != 5) return false;
    for (int i = 0; i < int16_t(R16(b, font + 152)); ++i) {
        const uint32_t sheet = ReadGuestU32(b, font + 164 + 4 * uint32_t(i));
        if (Plausible(sheet) && R16(b, sheet + 8) == size) return true;
    }
    return false;
}

// The rounded plate and the symbol. Points in twips (20ths of a unit).
bool BuildShape(uint8_t* b, Crew& crew) {
    std::vector<float> plate, symbol;
    std::vector<std::pair<float, float>> edge;
    const float w = crew.width, h = kHeight, r = kCorner;
    const float corner[4][3] = {{w - r, r, -90}, {w - r, h - r, 0}, {r, h - r, 90}, {r, r, 180}};
    for (const auto& c : corner)
        for (int i = 0; i <= 5; ++i) {
            const float a = (c[2] + 18.0f * float(i)) * 3.14159265f / 180.0f;
            edge.push_back({c[0] + r * std::cos(a), c[1] + r * std::sin(a)});
        }
    for (size_t i = 0; i < edge.size(); ++i) {
        const auto& p = edge[i];
        const auto& q = edge[(i + 1) % edge.size()];
        for (float v : {w / 2, h / 2, p.first, p.second, q.first, q.second}) plate.push_back(v * 20.0f);
    }
    for (int i = 0; crew.symbol && i < crew.symbol->vertices; ++i) {
        symbol.push_back((kSymbolX + crew.symbol->xy[2 * i] * kSymbolSize / 1000.0f) * 20.0f);
        symbol.push_back(((h - kSymbolSize) / 2 + crew.symbol->xy[2 * i + 1] * kSymbolSize / 1000.0f) * 20.0f);
    }
    const uint32_t stream_bytes = 4 * uint32_t(4 + plate.size() + 4 + symbol.size() + 1);
    const uint32_t shape = Allocate(48 + 80 + 16 + stream_bytes);
    if (!shape) return false;
    std::memset(b + shape, 0, 48 + 80 + 16 + stream_bytes);
    const uint32_t fills = shape + 48, lines = fills + 80;
    uint32_t at = lines + 16;
    WriteGuestU32(b, shape, kShapeVtable);
    b[shape + 8] = 1;
    WriteGuestU32(b, shape + 12, fills);
    WriteGuestU32(b, shape + 16, lines);
    WriteGuestU32(b, shape + 20, at);
    WriteGuestU32(b, shape + 24, stream_bytes / 4);
    W16(b, shape + 28, 2);
    W16(b, shape + 36, uint32_t(int(w * 20)));
    const uint32_t colors[2] = {0xFF000000u | crew.look.rgb, 0xFF000000u | kInk};
    for (int i = 0; i < 2; ++i) {
        const uint32_t fill = fills + 40 * uint32_t(i);
        WriteGuestU32(b, fill + 4, colors[i]);
        WriteGuestF32(b, fill + 8, 1.0f);
        WriteGuestF32(b, fill + 20, 1.0f);
    }
    auto put = [&](uint32_t v) { WriteGuestU32(b, at, v); at += 4; };
    auto fill = [&](uint32_t style, const std::vector<float>& points) {
        put(4); put(style); put(7); put(uint32_t(points.size() / 2));
        for (float v : points) { WriteGuestF32(b, at, v); at += 4; }
    };
    fill(1, plate);
    if (!symbol.empty()) fill(2, symbol);
    put(0);
    crew.shape = shape;
    Own(shape, 48);
    MC_INFO("[crew-plates] {}: shape 0x{:08X}, {} vertices, {:.1f} wide", crew.look.tag, shape,
            (plate.size() + symbol.size()) / 2, w);
    return true;
}

// The plate and the letters of a crew for the movie whose name field is `field`.
bool Ready(uint8_t* b, Crew& crew, int list, const swf::Movie& movie, uint32_t field) {
    if (crew.text[list] && crew.file[list] == movie.file) return true;
    const uint32_t font = ReadGuestU32(b, ReadGuestU32(b, movie.file + 24) + 4u * R16(b, field + kTextFont));
    if (!HasSheet(b, font, R16(b, field + kTextSize))) return false;
    if (!crew.shape) {
        crew.width = crew.tag_x + Advance(b, font, crew.look.tag.c_str()) * kTagSize + kRightPad;
        if (!BuildShape(b, crew)) return false;
    }
    if (!crew.text[list]) {
        crew.text[list] = Allocate(kTextBytes + 16);
        if (!crew.text[list]) return false;
        Own(crew.text[list], kTextBytes);
    }
    const uint32_t text = crew.text[list], string = text + kTextBytes;
    std::memcpy(b + text, b + field, kTextBytes);
    std::memset(b + string, 0, 16);
    std::memcpy(b + string, crew.look.tag.data(), std::min<size_t>(crew.look.tag.size(), 8));
    WriteGuestU32(b, text + 4, 0);
    WriteGuestU32(b, text + kTextString, string);
    WriteGuestU32(b, text + kTextVariable, string + 12);  // no variable: ""
    crew.file[list] = movie.file;
    return true;
}

// What a text field shows: blocks of 12 characters, each with the next one's address.
std::string TextOf(const uint8_t* b, uint32_t inst) {
    std::string out;
    for (uint32_t node = ReadGuestU32(b, inst + kInstText), n = 0; Plausible(node) && n < 8;
         node = ReadGuestU32(b, node + 12), ++n)
        for (int i = 0; i < 12; ++i) {
            if (!b[node + i]) return out;
            out.push_back(char(b[node + i]));
        }
    return out;
}

// Where the row's name stands without a plate. A plate in the row was put there.
float HomeOf(const uint8_t* b, uint32_t name, uint32_t plate) {
    float n[6], p[6];
    swf::GetMatrix(b, name, n);
    if (!plate) return n[4];
    swf::GetMatrix(b, plate, p);
    return std::min(n[4], p[4]);
}

void PutName(uint8_t* b, const Place& list, uint32_t name, float x, float fit) {
    float m[6];
    swf::GetMatrix(b, name, m);
    const float a = list.room > 0 ? fit : m[0];
    if (m[0] != a || m[4] != x) swf::SetMatrix(b, name, a, m[1], m[2], m[3], x, m[5]);
}

void Row(uint8_t* b, int l, const swf::Movie& movie, uint32_t row) {
    const Place& list = kLists[l];
    const uint32_t name = swf::FindChild(b, row, "slot");
    if (!name) return;
    uint32_t plate = swf::ChildAtDepth(b, row, kPlateDepth);
    uint32_t tag = swf::ChildAtDepth(b, row, kTagDepth);
    const float home = HomeOf(b, name, plate);
    const uint32_t field = ReadGuestU32(b, name + kInstChar);
    const std::string text = TextOf(b, name);
    Crew* crew = CrewOf(text);
    if (!crew || !Plausible(field) || b[field + 8] != 7 || !Ready(b, *crew, l, movie, field)) {
        if (plate) swf::SetVisible(b, plate, false);
        if (tag) swf::SetVisible(b, tag, false);
        if (plate) PutName(b, list, name, home, 1.0f);
        return;
    }
    if (!plate || !tag || ReadGuestU32(b, plate + kInstChar) != crew->shape ||
        ReadGuestU32(b, tag + kInstChar) != crew->text[l]) {
        const int free = swf::PoolFree(b, movie.ctx);
        if ((!plate || !tag) && free < 12) {
            if (g_logged_pool[l] != free) MC_WARN("[crew-plates] {}: {} instances left, no plate", list.movie, free);
            g_logged_pool[l] = free;
            return;
        }
        swf::Bind bind(b, movie.ctx);
        if (!bind.ok()) return;
        plate = swf::Place(b, row, kPlateDepth, crew->shape);
        if (plate) swf::SetMatrix(b, plate, 1, 0, 0, 1, home, 0);
        tag = swf::Place(b, row, kTagDepth, crew->text[l]);
        if (!plate || !tag) return;
    }
    const float k = list.height / kHeight;
    const uint32_t font = ReadGuestU32(b, ReadGuestU32(b, movie.file + 24) + 4u * R16(b, field + kTextFont));
    const float width = Advance(b, font, text.c_str()) * float(R16(b, field + kTextSize)) / 20.0f;
    const float after = home + (crew->width + kGap) * k;
    const float fit = list.room > 0 && width > list.room - after ? (list.room - after) / width : 1.0f;
    PutName(b, list, name, after, fit);
    swf::SetMatrix(b, plate, k, 0, 0, k, home, list.center - list.height / 2);
    // The letters keep the size of the name's field, one the font has, and are scaled.
    const float t = k * kTagSize * 20.0f / float(R16(b, field + kTextSize));
    swf::SetMatrix(b, tag, t, 0, 0, t, home + crew->tag_x * k, list.center - 0.43f * kTagSize * k);
    swf::SetTint(b, tag, kInk);
    for (uint32_t inst : {plate, tag}) {
        swf::KeepDrawn(b, inst);
        swf::SetVisible(b, inst, true);
    }
}

void Rows(uint8_t* base, int l, const swf::Movie& movie) {
    const uint32_t list = swf::FindParentOf(base, movie.root, "slotsE", kLists[l].mark, 5);
    const uint32_t names = list ? swf::FindChild(base, list, "slotsA") : 0;
    if (!names || swf::GetAlpha(base, list) == 0) return;
    for (int i = 0; i < kLists[l].rows; ++i) {
        char slot[8];
        std::snprintf(slot, sizeof slot, "slot%d", i);
        if (const uint32_t row = swf::FindChild(base, names, slot)) Row(base, l, movie, row);
    }
}

// The HUD's movies are not in the UI manager's map: its own manager holds them,
// +8 the entries, +12 how many.
void HudRows(uint8_t* base, uint32_t manager) {
    const uint32_t entries = ReadGuestU32(base, manager + 8);
    for (uint32_t i = 0; Plausible(entries) && i < R16(base, manager + 12); ++i) {
        swf::Movie movie;
        movie.entry = ReadGuestU32(base, entries + 4 * i);
        movie.ctx = Plausible(movie.entry) ? ReadGuestU32(base, movie.entry + 56) : 0;
        if (!Plausible(movie.ctx)) continue;
        movie.file = ReadGuestU32(base, movie.ctx + 28);
        movie.root = ReadGuestU32(base, movie.ctx + 32);
        if (Plausible(movie.file) && Plausible(movie.root)) Rows(base, 1, movie);
    }
}

}  // namespace

bool OwnsCharacter(uint32_t character) {
    if (character < g_owned_lo.load(std::memory_order_relaxed) ||
        character >= g_owned_hi.load(std::memory_order_relaxed)) return false;
    const size_t count = g_owned_count.load(std::memory_order_acquire);
    for (size_t i = 0; i < count; ++i)
        if (g_owned[i].load(std::memory_order_relaxed) == character) return true;
    return false;
}

void PlatesTick(uint8_t* base) {
    ClientTick();
    Refresh();
    swf::Movie movie;
    if (g_drawn && swf::FindMovie(base, kLists[0].movie, movie) && movie.enabled) Rows(base, 0, movie);
}

}  // namespace larecomp::crew

extern "C" REX_FUNC(rex_sub_8223D648) {
    const uint32_t manager = ctx.r3.u32;
    __imp__rex_sub_8223D648(ctx, base);
    if (larecomp::crew::g_drawn) larecomp::crew::HudRows(base, manager);
}

// swfFILE::measure(size f1, file r3, font r4, string r6). The HUD's list is as wide as
// its longest name (MeasureCols_pl, "Dev Gothic" 22): a name counts with its plate.
extern "C" REX_FUNC(rex_sub_825ED738) {
    using namespace larecomp::crew;
    const uint32_t font = ctx.r4.u32, string = ctx.r6.u32;
    const bool list = ctx.f1.f64 == 22.0 && !g_list->players.empty() && Plausible(font) && Plausible(string) &&
                      std::strcmp(reinterpret_cast<const char*>(base + font), "Dev Gothic") == 0;
    const Crew* crew = list ? CrewOf(reinterpret_cast<const char*>(base + string)) : nullptr;
    __imp__rex_sub_825ED738(ctx, base);
    if (crew) {
        const float k = kLists[1].height / kHeight;
        const float plate = crew->width > 0 ? crew->width : crew->tag_x + kTagSize * 2.0f + kRightPad;
        ctx.f1.f64 += double((kGap + plate) * k);
    }
}

#else
namespace larecomp::crew {
void PlatesTick(uint8_t*) {}
bool OwnsCharacter(uint32_t) { return false; }
}  // namespace larecomp::crew
#endif
