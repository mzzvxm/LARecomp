// The pause menu's SAVE GAME, and any other save the player asks for.
//
// The row sends CAREER_AUTOSAVE, the event the game's own autosaves send, so it
// is amended to send our own event first (player_save_rules.h).
//   sub_826C1EB8  the career's handler of it (the event at +8504). It saves
//                 nothing when the career's +292 (the save data's first byte)
//                 is 0, or in some online sessions.
//   sub_822008B8  (manager, off) sets Autosave: the options screen and the save
//                 dialogs. We never call it.
//   save manager  +10096 Autosave off: the save start returns at once and the
//                 manager's update does nothing. The options screen clears it
//                 and calls the manager itself. +10092 and +10850 are not both 0
//                 while a save or what follows it is under way. Vtable +8
//                 starts a save.
//   sub_822003A8  a save's completion; the event at +84 is the one that means
//                 "written". The +10851 byte is not enough: it also reads 1
//                 after "continue without saving".

#include "player_save.h"

#ifndef REXGLUE_HAS_XEO3_TARGET
#include "logging.h"
#include "mc_engine/ui/save_notice.h"
#include "player_save_rules.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>

#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>
#include "larecomp_guest.h"
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/function_dispatcher.h>

REX_EXTERN(__imp__rex_sub_822003A8);
REX_EXTERN(__imp__rex_sub_822008B8);
REX_EXTERN(__imp__rex_sub_826C1EB8);

namespace {

using mc::player_save::SaveState;
using mc::player_save::Step;

constexpr uint32_t kSaveManager = 0x82830B10;
constexpr uint32_t kSaveDisabled = 0x8286D850;  // the game's own "disablesave"
constexpr uint32_t kState = 10092;
constexpr uint32_t kSaveOff = 10096;
constexpr uint32_t kSaveRunning = 10850;
constexpr uint32_t kWrittenEvent = 84;
constexpr uint32_t kStartSaveSlot = 8;        // the manager's vtable: (manager, file name, 1)
constexpr uint32_t kCareerFile = 0x8201C590;  // "mc4.sav"
constexpr uint32_t kAutosaveEvent = 8504;     // in the career's listener
constexpr uint32_t kCareerMaySave = 292;

using Clock = std::chrono::steady_clock;
std::atomic<uint32_t> g_written{0};
mc::player_save::PlayerSave g_save;  // guest thread, as are the next two
void (*g_then_close)() = nullptr;
Clock::time_point g_last{};

uint32_t Load32(const uint8_t* base, uint32_t ea) {
    const uint8_t* p = base + ea;
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

PPCFunc* GuestFunction(uint32_t address) {
    auto* rt = REX_RUNTIME();
    return rt ? rt->FindFunction(address).value_or(nullptr) : nullptr;
}

SaveState Read(const uint8_t* base) {
    SaveState s;
    s.written = g_written.load(std::memory_order_acquire);
    s.manager = Load32(base, kSaveManager);
    if (!s.manager) return s;
    s.disabled = Load32(base, kSaveDisabled) != 0;
    s.off = base[s.manager + kSaveOff] != 0;
    s.busy = base[s.manager + kSaveRunning] || Load32(base, s.manager + kState);
    return s;
}

void LetThrough(uint8_t* base) {
    const SaveState s = Read(base);
    if (g_save.TakeThrough(s)) base[s.manager + kSaveOff] = 0;
}

void Started(uint8_t* base, bool allowed, uint32_t written_before) {
    const SaveState s = Read(base);
    g_save.Handled(allowed, s.busy || s.written != written_before);
}

void Act(uint8_t* base, Step step) {
    if (step == Step::kNone || step == Step::kWait) return;
    if (step == Step::kSaveAgain) {
        const uint32_t manager = Load32(base, kSaveManager);
        const uint32_t vtable = manager ? Load32(base, manager) : 0;
        PPCFunc* start = vtable ? GuestFunction(Load32(base, vtable + kStartSaveSlot)) : nullptr;
        LetThrough(base);
        const uint32_t before = g_written.load(std::memory_order_acquire);
        if (start) larecomp::guest::Call<uint32_t>(start, manager, kCareerFile, 1u);
        Started(base, true, before);
        return;
    }
    const bool closing = g_save.closing();
    if (step == Step::kSaved) {
        MC_INFO("[save] the save is written");
    } else if (step == Step::kClose) {
        MC_INFO("[save] the save is written; closing");
        if (g_then_close) g_then_close();
    } else {
        const bool refused = step == Step::kRefused;
        MC_WARN("[save] {}{}", refused ? "the game is not saving now" : "the save was not written",
                closing ? "; the game stays open" : "");
        mcla::ui::ShowSaveNotice(refused, closing);
    }
}

}  // namespace

bool AmendPauseMenu(std::string& text) { return mc::player_save::AmendPauseMenu(text); }

bool PlayerSaveEvent(uint8_t* base, uint32_t name) {
    const char* want = mc::player_save::kPauseSaveEvent;
    if (!name || std::strncmp(reinterpret_cast<const char*>(base + name), want, std::strlen(want) + 1) != 0) {
        return false;
    }
    MC_INFO("[save] SAVE GAME pressed on the pause menu");
    PlayerSaveRequest(base, true, nullptr);
    return true;
}

void PlayerSaveRequest(uint8_t* base, bool ready, void (*then_close)()) {
    if (then_close) g_then_close = then_close;
    if (!g_save.pending()) g_last = Clock::now();
    const Step step = g_save.Request(then_close != nullptr, ready, Read(base));
    LetThrough(base);
    Act(base, step);
}

void PlayerSaveTick(uint8_t* base) {
    if (!g_save.pending() && !g_save.holding()) return;
    const auto now = Clock::now();
    const float dt = std::min(std::chrono::duration<float>(now - g_last).count(), 1.0f);
    g_last = now;
    Act(base, g_save.Tick(Read(base), dt));
    const SaveState s = Read(base);
    if (g_save.PutBack(s)) {
        base[s.manager + kSaveOff] = 1;
        MC_INFO("[save] Autosave is off again (manager state {})", Load32(base, s.manager + kState));
    }
}

extern "C" REX_FUNC(rex_sub_826C1EB8) {
    const uint32_t listener = ctx.r3.u32;
    if (ctx.r4.u32 != Load32(base, listener + kAutosaveEvent)) {
        __imp__rex_sub_826C1EB8(ctx, base);
        return;
    }
    if (!g_save.pending()) {
        __imp__rex_sub_826C1EB8(ctx, base);
        return;
    }
    const bool allowed = base[listener + kCareerMaySave] != 0;
    const uint32_t before = g_written.load(std::memory_order_acquire);
    __imp__rex_sub_826C1EB8(ctx, base);
    if (!allowed) MC_WARN("[save] the career says not to save (+292 is 0)");
    Started(base, allowed, before);
}

extern "C" REX_FUNC(rex_sub_822008B8) {
    __imp__rex_sub_822008B8(ctx, base);
    g_save.Chosen();
}

extern "C" REX_FUNC(rex_sub_822003A8) {
    const uint32_t manager = ctx.r3.u32;
    const bool written = manager && ctx.r4.u32 == Load32(base, manager + kWrittenEvent);
    __imp__rex_sub_822003A8(ctx, base);
    if (written) g_written.fetch_add(1, std::memory_order_release);
}

#else
bool AmendPauseMenu(std::string&) { return false; }
bool PlayerSaveEvent(uint8_t*, uint32_t) { return false; }
void PlayerSaveRequest(uint8_t*, bool, void (*)()) {}
void PlayerSaveTick(uint8_t*) {}
#endif  // REXGLUE_HAS_XEO3_TARGET
