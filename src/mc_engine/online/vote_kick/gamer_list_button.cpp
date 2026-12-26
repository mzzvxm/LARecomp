// SPDX-License-Identifier: GPL-3.0-only
//
// VOTE TO KICK on the game's own list of players: the online GPS map's GAMER
// LIST (state GPSPlayerList, class mcNavGamerList). X calls a vote on the
// highlighted player.
//
//   tune/ui/net/navsystem.sc.xml  the screen. OLPL_PromptMap holds its button
//                 prompts, one state each; ours is added as the last.
//   sub_8228A7B0  (net, prompts): shows or hides each prompt, every frame the
//                 screen is up. It knows them by words in their names ("spectat",
//                 "card"...), and ours has none of those. On a change the caller
//                 (mcLobbyUI::Update) posts net.gamerListChange, on which the
//                 lobby's list sets its prompts again; this list gets the same.
//   sub_82288040  mcNavGamerList::OnEvent(list, _, source, _, &event, _), with
//                 the events of the pad's buttons: 56 is X, 57 is Y (spectate).
//   sub_8228A1A0  (out, list): the highlighted player, as net.SetSelectedGamer
//                 finds it: out[0] = the gamer, 0 on an [OPEN] row.
//
#include "vote_kick.h"

#include <string>

#include "mc_engine/hooks/hooks_internal.h"

#ifndef REXGLUE_HAS_XEO3_TARGET

#include <cstdint>
#include <cstring>
#include <string_view>

#include <rex/kernel/function_dispatcher.h>
#include <rex/kernel/title_runtime.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "larecomp_guest.h"
#include "larecomp_log.h"
#include "mc_engine/menus/pause_menu.h"
#include "mc_engine/online/online_common.h"
#include "mc_engine/online/system_link.h"

REX_EXTERN(__imp__rex_sub_8228A7B0);
REX_EXTERN(__imp__rex_sub_82288040);

namespace {

constexpr char kPromptState[] = "RxVoteKick";
constexpr char kPromptText[] = "RxVoteKickPrompt";
constexpr std::string_view kPromptsState = "OLPL_PromptMap";
constexpr std::string_view kListState = "GPSPlayerList";

constexpr uint32_t kFindState = 0x821FA230;       // (name) -> state
constexpr uint32_t kSelectedGamer = 0x8228A1A0;
constexpr uint32_t kPlaySound = 0x821E6800;
constexpr uint32_t kSelectSound = 0x8282600C;     // -> its name
constexpr uint32_t kUiManager = 0x8286D804;
constexpr uint32_t kUiMachineAt = 52, kPadSourceAt = 263120;
constexpr uint32_t kStateFlagsAt = 16, kStateNameAt = 20, kStateNextAt = 36, kStateChildAt = 44;
constexpr uint32_t kStateActive = 0x80;
constexpr uint32_t kShowSlot = 76;                // state vtable: (state, shown)
constexpr uint32_t kGamerAddressAt = 16 + 4;      // its XNADDR's online address, which is the relay's for it
constexpr uint32_t kEventX = 56;

// The game's UI thread only.
uint32_t g_list_name = 0;  // guest copy of kListState
uint32_t g_selected = 0;   // three words for sub_8228A1A0

PPCFunc* Find(uint32_t address) {
    auto* rt = REX_RUNTIME();
    return rt ? rt->FindFunction(address).value_or(nullptr) : nullptr;
}

bool Named(rex::kernel::GuestAddressSpace* mem, uint32_t state, std::string_view name) {
    return IsGuestPtr(state) && GuestCStr(mem, GuestRead32(mem, state + kStateNameAt), 64) == name;
}

bool Prepare(rex::kernel::GuestAddressSpace* mem, uint8_t* base) {
    if (g_selected) return true;
    const uint32_t name = mem->SystemHeapAlloc(uint32_t(kListState.size()) + 1, 0x10);
    const uint32_t words = mem->SystemHeapAlloc(16, 0x10);
    if (!name || !words) return false;
    std::memcpy(base + name, kListState.data(), kListState.size());
    base[name + kListState.size()] = 0;
    g_list_name = name;
    g_selected = words;
    return true;
}

// The relay's address of the highlighted player; 0 for an [OPEN] row.
uint32_t Highlighted(rex::kernel::GuestAddressSpace* mem, uint8_t* base, uint32_t list) {
    PPCFunc* selected = Find(kSelectedGamer);
    if (!selected || !IsGuestPtr(list) || !Prepare(mem, base)) return 0;
    larecomp::guest::Call<uint32_t>(selected, g_selected, list);
    const uint32_t gamer = GuestRead32(mem, g_selected);
    return IsGuestPtr(gamer) ? GuestRead32(mem, gamer + kGamerAddressAt) : 0;
}

void ShowPrompt(rex::kernel::GuestAddressSpace* mem, uint8_t* base, uint32_t prompts) {
    if (!Named(mem, prompts, kPromptsState)) return;
    uint32_t ours = GuestRead32(mem, prompts + kStateChildAt);
    for (int n = 0; n < 16 && IsGuestPtr(ours) && !Named(mem, ours, kPromptState); ++n)
        ours = GuestRead32(mem, ours + kStateNextAt);
    if (!Named(mem, ours, kPromptState) || !Prepare(mem, base)) return;

    PPCFunc* find = Find(kFindState);
    const uint32_t list = find ? larecomp::guest::Call<uint32_t>(find, g_list_name) : 0;
    bool shown = false;
    if (IsGuestPtr(list) && (GuestRead32(mem, list + kStateFlagsAt) & kStateActive) &&
        SystemLinkOnlineConnected() && SystemLinkSessionUp()) {
        larecomp::vote_kick::PlayerListShown();
        shown = larecomp::vote_kick::CanCallVoteOn(Highlighted(mem, base, list));
    }
    if (shown) PauseMenuSetGameString(kPromptText, "VOTE TO KICK");
    if (PPCFunc* show = Find(GuestRead32(mem, GuestRead32(mem, ours) + kShowSlot)))
        larecomp::guest::Call<uint32_t>(show, ours, uint32_t(shown));
}

// X on the list. True when it called a vote.
bool CallVote(rex::kernel::GuestAddressSpace* mem, uint8_t* base, uint32_t list) {
    if (!Named(mem, list, kListState)) return false;
    const uint32_t vip = Highlighted(mem, base, list);
    if (!larecomp::vote_kick::CanCallVoteOn(vip)) return false;
    larecomp::vote_kick::CallVoteOn(vip);
    if (PPCFunc* play = Find(kPlaySound)) larecomp::guest::Call<uint32_t>(play, GuestRead32(mem, kSelectSound));
    LARECOMP_APP_INFO("[vote] called from the player list");
    return true;
}

}  // namespace

extern "C" REX_FUNC(rex_sub_8228A7B0) {
    const uint32_t prompts = ctx.r4.u32;
    __imp__rex_sub_8228A7B0(ctx, base);
    if (auto* mem = larecomp::guest::AddressSpace()) ShowPrompt(mem, base, prompts);
}

extern "C" REX_FUNC(rex_sub_82288040) {
    auto* mem = larecomp::guest::AddressSpace();
    if (mem && IsGuestPtr(ctx.r7.u32) && GuestRead32(mem, ctx.r7.u32) == kEventX &&
        ctx.r5.u32 == GuestRead32(mem, GuestRead32(mem, kUiManager) + kUiMachineAt) + kPadSourceAt &&
        CallVote(mem, base, ctx.r3.u32)) {
        ctx.r3.u64 = 1;
        return;
    }
    __imp__rex_sub_82288040(ctx, base);
}

bool AmendGamerList(std::string& text) {
    const size_t prompts = text.find("<state id=\"OLPL_PromptMap\"");
    if (prompts == std::string::npos) return false;
    const size_t card = text.find("id=\"OLPLPrompt_Card\"", prompts);
    if (card == std::string::npos) return false;
    constexpr std::string_view kClose = "</state>";
    const size_t at = text.find(kClose, card);
    const size_t list = text.find("<state id=\"GPSPlayerList\"");
    const size_t list_body = list == std::string::npos ? list : text.find('>', list);
    if (at == std::string::npos || list_body == std::string::npos || list_body > prompts) return false;
    PauseMenuSetGameString(kPromptText, "VOTE TO KICK");
    text.insert(at + kClose.size(), std::string("\r\n        <state id=\"") + kPromptState + "\" desc=\"" + kPromptText +
                                        "\"><data name=\"fs_iconID\" expr=\"3\"></data></state>");
    // Before that place in the file, so it is still right. The lobby's list has the same line.
    text.insert(list_body + 1,
                "\r\n            <transition event=\"net.gamerListChange\" "
                "target=\"nav.SetPrompt(OLPL_PromptMap)\"></transition>");
    return true;
}

#else  // REXGLUE_HAS_XEO3_TARGET

bool AmendGamerList(std::string&) { return false; }

#endif  // REXGLUE_HAS_XEO3_TARGET
