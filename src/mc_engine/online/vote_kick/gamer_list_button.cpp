// SPDX-License-Identifier: GPL-3.0-only
//
// VOTE TO KICK and BUY CAR on the game's own list of players: the online GPS
// map's GAMER LIST (state GPSPlayerList, class mcNavGamerList). X calls a vote
// on the highlighted player, RB pressed twice buys a copy of their car.
//
//   tune/ui/net/navsystem.sc.xml  the screen. OLPL_PromptMap holds its button
//                 prompts, one state each; ours are added as the last.
//   sub_8228A7B0  (net, prompts): shows or hides each prompt, every frame the
//                 screen is up. It knows them by words in their names ("spectat",
//                 "card"...), and ours have none of those. On a change the caller
//                 (mcLobbyUI::Update) posts net.gamerListChange, on which the
//                 lobby's list sets its prompts again; this list gets the same.
//                 Only what shows counts as a change, not the words: a prompt
//                 whose words change is hidden for one frame.
//   sub_82288040  mcNavGamerList::OnEvent(list, _, source, _, &event, _), with
//                 the events of the pad's buttons: 56 is X, 57 is Y (spectate), 59 is RB,
//                 which this list does nothing with.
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
#include "mc_engine/hooks/menu_xml_rules.h"
#include "mc_engine/menus/pause_menu.h"
#include "mc_engine/online/car_market/car_market.h"
#include "mc_engine/online/online_common.h"
#include "mc_engine/online/online_toast.h"
#include "mc_engine/online/system_link.h"
#include "vote_session.h"

REX_EXTERN(__imp__rex_sub_8228A7B0);
REX_EXTERN(__imp__rex_sub_82288040);

namespace {

constexpr char kPromptState[] = "RxVoteKick";
constexpr char kPromptText[] = "RxVoteKickPrompt";
constexpr char kBuyState[] = "RxBuyCar";
constexpr char kBuyText[] = "RxBuyCarPrompt";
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
constexpr uint32_t kEventX = 56, kEventRb = 59;
constexpr int kIconRb = 6;
constexpr int64_t kSureForMs = 4000;               // between the two presses

// The game's UI thread only.
uint32_t g_list_name = 0;  // guest copy of kListState
uint32_t g_selected = 0;   // three words for sub_8228A1A0

// The first press: the second one only counts on the same player, with the same car.
struct Sure {
    uint32_t vip = 0;
    uint64_t car = 0;
    int64_t until = 0;
};
Sure g_sure;
// The highlighted player's car changed under the player's thumb: RB waits, so the new price is read first.
constexpr int64_t kNewCarMs = 1500;
Sure g_seen;  // `until`: when RB counts again
std::string g_buy_words;  // on screen now

bool IsSure(uint32_t vip, const larecomp::car_market::Item& item) {
    return g_sure.vip == vip && g_sure.car == item.car && larecomp::vote_kick::Session::Now() < g_sure.until;
}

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

uint32_t Prompt(rex::kernel::GuestAddressSpace* mem, uint32_t prompts, std::string_view name) {
    uint32_t state = GuestRead32(mem, prompts + kStateChildAt);
    for (int n = 0; n < 16 && IsGuestPtr(state) && !Named(mem, state, name); ++n)
        state = GuestRead32(mem, state + kStateNextAt);
    return Named(mem, state, name) ? state : 0;
}

void Show(rex::kernel::GuestAddressSpace* mem, uint32_t prompt, bool shown) {
    if (!prompt) return;
    if (PPCFunc* show = Find(GuestRead32(mem, GuestRead32(mem, prompt) + kShowSlot)))
        larecomp::guest::Call<uint32_t>(show, prompt, uint32_t(shown));
}

// The words of the buy prompt for this player; empty hides it.
std::string BuyWords(uint32_t vip) {
    const auto item = larecomp::car_market::ForSale(vip);
    if (!item || !item->price) return {};
    if (g_seen.vip != vip)
        g_seen = {vip, item->car, 0};
    else if (g_seen.car != item->car)
        g_seen = {vip, item->car, larecomp::vote_kick::Session::Now() + kNewCarMs};
    if (larecomp::car_market::Busy()) return "BUYING...";
    return (IsSure(vip, *item) ? "PRESS AGAIN TO BUY (" : "BUY CAR (") + larecomp::car_market::Money(item->price) + ")";
}

void ShowPrompts(rex::kernel::GuestAddressSpace* mem, uint8_t* base, uint32_t prompts) {
    if (!Named(mem, prompts, kPromptsState)) return;
    const uint32_t kick = Prompt(mem, prompts, kPromptState), buy = Prompt(mem, prompts, kBuyState);
    if ((!kick && !buy) || !Prepare(mem, base)) return;

    PPCFunc* find = Find(kFindState);
    const uint32_t list = find ? larecomp::guest::Call<uint32_t>(find, g_list_name) : 0;
    bool can_kick = false;
    std::string buy_words;
    if (IsGuestPtr(list) && (GuestRead32(mem, list + kStateFlagsAt) & kStateActive) &&
        SystemLinkOnlineConnected() && SystemLinkSessionUp()) {
        larecomp::vote_kick::PlayerListShown();
        larecomp::car_market::Shown();
        const uint32_t vip = Highlighted(mem, base, list);
        can_kick = larecomp::vote_kick::CanCallVoteOn(vip);
        buy_words = BuyWords(vip);
    }
    if (can_kick) PauseMenuSetGameString(kPromptText, "VOTE TO KICK");
    Show(mem, kick, can_kick);
    const bool turn = !buy_words.empty() && !g_buy_words.empty() && buy_words != g_buy_words;
    g_buy_words = turn ? std::string() : buy_words;
    if (!g_buy_words.empty()) PauseMenuSetGameString(kBuyText, g_buy_words.c_str());
    Show(mem, buy, !g_buy_words.empty());
}

void PlaySelect(rex::kernel::GuestAddressSpace* mem) {
    if (PPCFunc* play = Find(kPlaySound)) larecomp::guest::Call<uint32_t>(play, GuestRead32(mem, kSelectSound));
}

// X on the list. True when it called a vote.
bool CallVote(rex::kernel::GuestAddressSpace* mem, uint8_t* base, uint32_t list) {
    if (!Named(mem, list, kListState)) return false;
    const uint32_t vip = Highlighted(mem, base, list);
    if (!larecomp::vote_kick::CanCallVoteOn(vip)) return false;
    larecomp::vote_kick::CallVoteOn(vip);
    PlaySelect(mem);
    LARECOMP_APP_INFO("[vote] called from the player list");
    return true;
}

// RB on the list. True when the highlighted player's car is for sale.
bool BuyCar(rex::kernel::GuestAddressSpace* mem, uint8_t* base, uint32_t list) {
    namespace market = larecomp::car_market;
    if (!Named(mem, list, kListState)) return false;
    const uint32_t vip = Highlighted(mem, base, list);
    const auto item = market::ForSale(vip);
    if (!item || !item->price) return false;
    if (market::Busy()) return true;
    if (g_seen.vip == vip && (g_seen.car != item->car || larecomp::vote_kick::Session::Now() < g_seen.until)) return true;
    PlaySelect(mem);
    if (item->block != market::Block::kNone) {
        larecomp::OnlineToastNotice(market::Why(item->block));
    } else if (IsSure(vip, *item)) {
        g_sure = {};
        market::Buy(vip, item->car);
    } else {
        g_sure = {vip, item->car, larecomp::vote_kick::Session::Now() + kSureForMs};
    }
    return true;
}

}  // namespace

extern "C" REX_FUNC(rex_sub_8228A7B0) {
    const uint32_t prompts = ctx.r4.u32;
    __imp__rex_sub_8228A7B0(ctx, base);
    if (auto* mem = larecomp::guest::AddressSpace()) ShowPrompts(mem, base, prompts);
}

extern "C" REX_FUNC(rex_sub_82288040) {
    auto* mem = larecomp::guest::AddressSpace();
    const uint32_t event = mem && IsGuestPtr(ctx.r7.u32) ? GuestRead32(mem, ctx.r7.u32) : 0;
    if ((event == kEventX || event == kEventRb) &&
        ctx.r5.u32 == GuestRead32(mem, GuestRead32(mem, kUiManager) + kUiMachineAt) + kPadSourceAt &&
        (event == kEventX ? CallVote(mem, base, ctx.r3.u32) : BuyCar(mem, base, ctx.r3.u32))) {
        ctx.r3.u64 = 1;
        return;
    }
    __imp__rex_sub_82288040(ctx, base);
}

bool AmendGamerList(std::string& text, std::string* missing) {
    mc::menu_xml::GamerWords words;
    words.prompt_state = kPromptState;
    words.prompt_key = kPromptText;
    const mc::menu_xml::GamerResult result = mc::menu_xml::AddGamerList(text, words);
    if (missing) *missing = result.missing;
    if (result.changed() || result.already) PauseMenuSetGameString(kPromptText, "VOTE TO KICK");
    words.prompt_state = kBuyState;
    words.prompt_key = kBuyText;
    words.icon = kIconRb;
    const mc::menu_xml::GamerResult buy = mc::menu_xml::AddGamerList(text, words);
    if (buy.changed() || buy.already) PauseMenuSetGameString(kBuyText, "BUY CAR");
    return result.changed() || buy.changed();
}

#else  // REXGLUE_HAS_XEO3_TARGET

bool AmendGamerList(std::string&, std::string*) { return false; }

#endif  // REXGLUE_HAS_XEO3_TARGET
