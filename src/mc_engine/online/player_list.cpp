// The lists of a room's players when they do not all fit.
//
// How the game does it (IDB): two lists share sub_82286AB8, which fills the rows, one
// group (team) after the other, through sub_82286498(list, team, group, paged, rows
// left). +116 = rows filled, +124 = this player's row, -1 none.
//   Lobby and GPS (mcNavGamerList, vtable 0x82024C44): 16 rows, the size of the movie's
//   panel. Players past them were not reachable.
//   Free roam HUD (mcHudGamerList, vtable 0x8202471C): 8 rows and two pages. When a
//   group does not fit, the list keeps the team (+108) and how many of it were on the
//   page (+112), and every few seconds the tick (sub_82284528) flips +132 between the
//   first page and "skip those". The second page keeps its own 8 rows the same way, so
//   the 17th player was on neither.
//   Both keep the last row for this player as long as it has none (0x82286604): the
//   players ranked between that row and this player are left out without counting as
//   left out, so on the HUD they were on no page, and with this player last there was
//   no second page at all.
//
// Here:
//   - who is left out for this player's row is known (the test is made when a player is
//     about to get the row, 0x82286804, instead of before looking at them);
//   - the HUD has as many pages as the players need;
//   - the lobby list is a window over all players: going past its last or first row
//     moves the window by one. This player's row stays in view, as in the game.
// While everybody fits nothing is left out and both lists are the game's.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include <algorithm>
#include <chrono>
#include <cstring>

#include "larecomp_guest.h"

REX_EXTERN(__imp__rex_sub_82286498);
REX_EXTERN(__imp__rex_sub_82286AB8);
REX_EXTERN(__imp__rex_sub_82284490);
REX_EXTERN(__imp__rex_sub_82636EB8);
REX_EXTERN(__imp__rex_sub_82636F50);
REX_EXTERN(rex_sub_821E6800);

namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kLobbyList = 0x82024C44u, kHudList = 0x8202471Cu;  // vtables
constexpr uint32_t kDirty = 52, kSelected = 68, kEnabled = 98;
constexpr uint32_t kPageTeam = 108, kPageSkip = 112, kRows = 116, kOwnRow = 124;
constexpr uint32_t kSoundUp = 0x82826014u, kSoundDown = 0x82826018u;
constexpr int kLobbyRows = 16;
constexpr auto kClosedAfter = std::chrono::seconds(1);  // a list not ticked for this long was closed

// The game fills and ticks its lists on one thread.
struct Fill {            // the group being filled
    bool keep_row = false;   // only this player may take the last row
    int left_out = 0;        // others who would have
} g_fill;

struct Lobby {
    int top = 0;             // others above the window
    int above = 0;           // of them, passed in this fill
    bool more = false;       // others below it
    Clock::time_point ticked{};
} g_lobby;

struct Hud {
    uint32_t list = 0;       // whose next page this is, 0 none
    int team = 0, skip = 0;
} g_next;

uint8_t* Base() { return larecomp::guest::Membase(); }
int32_t Rd32(uint32_t a) {
    uint32_t v;
    std::memcpy(&v, Base() + a, 4);
    return int32_t(__builtin_bswap32(v));
}
void Wr32(uint32_t a, int32_t value) {
    const uint32_t v = __builtin_bswap32(uint32_t(value));
    std::memcpy(Base() + a, &v, 4);
}
bool Is(uint32_t list, uint32_t vtable) { return uint32_t(Rd32(list)) == vtable; }

// Moves the lobby's window by one if the selection is at its edge.
bool Scroll(uint32_t list, int by) {
    if (!Is(list, kLobbyList) || Base()[list + kEnabled] == 0) return false;
    const int selected = Rd32(list + kSelected), own = Rd32(list + kOwnRow), rows = Rd32(list + kRows);
    if (by > 0) {
        const int last = own == rows - 1 ? rows - 2 : rows - 1;
        if (!g_lobby.more || selected < last) return false;
    } else {
        if (g_lobby.top == 0 || selected > (own == 0 ? 1 : 0)) return false;
    }
    g_lobby.top += by;
    Base()[list + kDirty] = 1;
    larecomp::guest::Call<void>(rex_sub_821E6800, uint32_t(Rd32(by > 0 ? kSoundDown : kSoundUp)));
    return true;
}

}  // namespace

// Fills all rows of a list.
extern "C" REX_FUNC(rex_sub_82286AB8) {
    const uint32_t list = ctx.r3.u32, paged = ctx.r4.u32;
    if (Is(list, kHudList)) g_next.list = 0;
    if (!Is(list, kLobbyList)) return __imp__rex_sub_82286AB8(ctx, base);
    g_lobby.above = 0;
    g_lobby.more = false;
    __imp__rex_sub_82286AB8(ctx, base);
    // Players left: the window goes back up until it is full.
    const int rows = Rd32(list + kRows);
    if (g_lobby.top == 0 || g_lobby.more || rows >= kLobbyRows) return;
    g_lobby.top = std::max(0, std::min(g_lobby.top, g_lobby.above) - (kLobbyRows - rows));
    g_lobby.above = 0;
    ctx.r3.u64 = list;
    ctx.r4.u64 = paged;
    __imp__rex_sub_82286AB8(ctx, base);
}

// Fills the rows of one group: (list, team, group, paged, rows left).
extern "C" REX_FUNC(rex_sub_82286498) {
    const uint32_t list = ctx.r3.u32;
    const int team = ctx.r4.s32;
    const bool paged = (ctx.r6.u32 & 0xFF) != 0;
    g_fill = {};
    __imp__rex_sub_82286498(ctx, base);
    if (g_fill.left_out == 0) return;
    if (Is(list, kLobbyList)) {
        g_lobby.more = true;
    } else if (Is(list, kHudList) && !paged) {
        // The next page starts with the first one left out: this player's row does not count.
        Wr32(list + kPageTeam, team);
        Wr32(list + kPageSkip, ctx.r3.s32 - (Rd32(list + kOwnRow) >= 0 ? 1 : 0));
    }
}

// 0x82286638 (before mr r31,r27) in sub_82286498: one row left and this player has
// none. True: look at the next player as usual (0x82286684).
bool PlayerList_82286638(PPCRegister& r24) {
    if (!Is(r24.u32, kLobbyList) && !Is(r24.u32, kHudList)) return false;
    g_fill.keep_row = true;
    return true;
}

// 0x82286804: the player r31 is about to get the next row of the list r24; r27 = this
// player. True: no row, go on with the next player (0x82286820).
bool PlayerList_82286804(PPCRegister& r24, PPCRegister& r31, PPCRegister& r27) {
    if (r31.u32 == r27.u32) return false;
    if (Is(r24.u32, kLobbyList) && g_lobby.above < g_lobby.top) {
        ++g_lobby.above;
        return true;
    }
    if (!g_fill.keep_row) return false;
    ++g_fill.left_out;
    return true;
}

// 0x82286834: the list r24 has no row for another player of the team r16; r5 = rows of
// this group, r25 = its players skipped as earlier pages', r20 = is this a later page.
// True: the list does not keep this group for its next page (0x8228684C).
bool PlayerList_82286834(PPCRegister& r24, PPCRegister& r16, PPCRegister& r5, PPCRegister& r25,
                         PPCRegister& r20) {
    if (Is(r24.u32, kLobbyList)) {
        g_lobby.more = true;
        return false;
    }
    if (!Is(r24.u32, kHudList) || (r20.u32 & 0xFF) == 0) return false;
    if (g_next.list == 0) g_next = {r24.u32, r16.s32, r5.s32 + r25.s32};
    return true;
}

// 0x82284598 (before stb r6,132(r31)) in the HUD list's tick: r6 = the page flag it
// flips to. After a later page that did not have everybody, one more later page.
void PlayerList_82284598(PPCRegister& r31, PPCRegister& r6) {
    if ((r6.u32 & 0xFF) != 0 || g_next.list != r31.u32) return;
    r6.u64 = 1;
    Wr32(r31.u32 + kPageTeam, g_next.team);
    Wr32(r31.u32 + kPageSkip, g_next.skip);
}

// Both lists' tick.
extern "C" REX_FUNC(rex_sub_82284490) {
    if (Is(ctx.r3.u32, kLobbyList)) {
        const auto now = Clock::now();
        if (now - g_lobby.ticked > kClosedAfter) g_lobby.top = 0;
        g_lobby.ticked = now;
    }
    __imp__rex_sub_82284490(ctx, base);
}

// Up and down in any list of the menus.
extern "C" REX_FUNC(rex_sub_82636EB8) {
    if (!Scroll(ctx.r3.u32, -1)) __imp__rex_sub_82636EB8(ctx, base);
}
extern "C" REX_FUNC(rex_sub_82636F50) {
    if (!Scroll(ctx.r3.u32, 1)) __imp__rex_sub_82636F50(ctx, base);
}

#else
#include <rex/ppc/context.h>
void PlayerList_82284598(PPCRegister&, PPCRegister&) {}
bool PlayerList_82286638(PPCRegister&) { return false; }
bool PlayerList_82286804(PPCRegister&, PPCRegister&, PPCRegister&) { return false; }
bool PlayerList_82286834(PPCRegister&, PPCRegister&, PPCRegister&, PPCRegister&, PPCRegister&) { return false; }
#endif
