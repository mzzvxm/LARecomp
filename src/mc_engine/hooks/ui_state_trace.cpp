// TEMPORARY diagnostic: logs the UI state machine around the tournament start that
// leaves the map camera on screen. Remove once the cause is fixed.
//
// State flags at +16: 0x20 (setter sub_826375B0), 0x80 receives events (setter
// sub_826352C8), 0x100 active (sub_82637680 sets it and runs onactivate,
// sub_82637738 clears it and runs ondeactivate). +20 name, +32 parent.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>

#include <cstdint>
#include <cstdio>
#include <string>

#include "mc_engine/core/logging.h"
#include "mc_engine/core/player_save.h"

REX_EXTERN(__imp__rex_sub_822247A8);  // UI logic tick (runs the state change machine)
REX_EXTERN(__imp__rex_sub_826375B0);  // state: set / clear 0x20
REX_EXTERN(__imp__rex_sub_826352C8);  // state: set / clear 0x80
REX_EXTERN(__imp__rex_sub_82637680);  // state: set 0x100
REX_EXTERN(__imp__rex_sub_82637738);  // state: clear 0x100
REX_EXTERN(__imp__rex_sub_8268B770);  // mcEventManager::SendEvent
REX_EXTERN(__imp__rex_sub_822D4CC0);  // mcOnlineTournament: ask for the tournament
REX_EXTERN(__imp__rex_sub_82641610);  // tournament form: shown

namespace {

uint32_t Read32(const uint8_t* base, uint32_t addr) {
    return (uint32_t(base[addr + 0]) << 24) | (uint32_t(base[addr + 1]) << 16) |
           (uint32_t(base[addr + 2]) << 8) | uint32_t(base[addr + 3]);
}

bool Readable(uint32_t addr) {
    return (addr >= 0x40000000u && addr < 0x50000000u) ||
           (addr >= 0x82000000u && addr < 0x83000000u) ||
           (addr >= 0xA0000000u && addr < 0xFFD00000u);
}

std::string CString(const uint8_t* base, uint32_t addr) {
    std::string out;
    if (!Readable(addr)) return "?";
    for (uint32_t i = 0; i < 64; ++i) {
        const char c = static_cast<char>(base[addr + i]);
        if (!c) break;
        out += (c >= 32 && c < 127) ? c : '.';
    }
    return out;
}

// "grandparent/parent/name"
std::string StatePath(const uint8_t* base, uint32_t state) {
    std::string path;
    for (int depth = 0; depth < 4 && Readable(state); ++depth) {
        const std::string name = CString(base, Read32(base, state + 20));
        path = path.empty() ? name : name + "/" + path;
        state = Read32(base, state + 32);
    }
    return path;
}

void LogState(const uint8_t* base, const char* what, uint32_t state, uint32_t value,
              uint32_t before, uint32_t caller) {
    if (!Readable(state)) return;
    const uint32_t after = Read32(base, state + 16);
    if (after == before) return;
    MC_DEBUG("[uitrace] {} {} {} flags {:03X} -> {:03X} from {:08X}", what, value,
            StatePath(base, state), before, after, caller);
}

uint32_t Flags(const uint8_t* base, uint32_t state) {
    return Readable(state) ? Read32(base, state + 16) : 0;
}

// The UI state change machine, ticked by sub_822247A8. +263100 is its phase
// (1 begin exit, 2 wait exit transition, 3 end exit, 4 enter). Three rings of
// eight states follow, each with its head at +36 and count at +40.
constexpr uint32_t kUiPhase = 263100;
constexpr uint32_t kUiLeaveRing = 264008;
constexpr uint32_t kUiFinishRing = 264096;
constexpr uint32_t kUiWaitRing = 264184;
constexpr double kStuckSeconds = 8.0;

std::string Ring(const uint8_t* base, uint32_t ring) {
    const uint32_t head = Read32(base, ring + 36), count = Read32(base, ring + 40);
    if (head > 7 || count > 7) return "?";
    std::string out;
    for (uint32_t i = 1; i <= count; ++i) {
        const uint32_t state = Read32(base, ring + 4 * ((head + i) % 8));
        if (!out.empty()) out += ", ";
        char tail[24];
        std::snprintf(tail, sizeof(tail), " %08X %03X", state, Flags(base, state));
        out += StatePath(base, state) + tail;
    }
    return "[" + out + "]";
}

void LogUiPhase(const uint8_t* base, uint32_t logic, double dt) {
    static uint32_t phase = 0;
    static double held = 0.0, next_report = kStuckSeconds;
    const uint32_t now = Read32(base, logic + kUiPhase);
    if (now != phase) {
        MC_DEBUG("[uitrace] ui phase {} -> {} after {:.2f}s leave {} finish {} wait {}", phase, now, held,
                Ring(base, logic + kUiLeaveRing), Ring(base, logic + kUiFinishRing),
                Ring(base, logic + kUiWaitRing));
        phase = now;
        held = 0.0;
        next_report = kStuckSeconds;
        return;
    }
    if (!now) return;
    held += dt;
    if (held < next_report) return;
    next_report += kStuckSeconds;
    MC_DEBUG("[uitrace] ui phase {} held {:.1f}s leave {} finish {} wait {}", now, held,
            Ring(base, logic + kUiLeaveRing), Ring(base, logic + kUiFinishRing),
            Ring(base, logic + kUiWaitRing));
}

}  // namespace

extern "C" REX_FUNC(rex_sub_822247A8) {
    const uint32_t logic = ctx.r3.u32;
    const double dt = ctx.f1.f64;
    __imp__rex_sub_822247A8(ctx, base);
    if (Readable(logic)) LogUiPhase(base, logic, dt);
}

extern "C" REX_FUNC(rex_sub_826375B0) {
    const uint32_t state = ctx.r3.u32, value = ctx.r4.u32 & 0xFF;
    const uint32_t caller = static_cast<uint32_t>(ctx.lr);
    const uint32_t before = Flags(base, state);
    __imp__rex_sub_826375B0(ctx, base);
    LogState(base, "s20", state, value, before, caller);
}

extern "C" REX_FUNC(rex_sub_826352C8) {
    const uint32_t state = ctx.r3.u32, value = ctx.r4.u32 & 0xFF;
    const uint32_t caller = static_cast<uint32_t>(ctx.lr);
    const uint32_t before = Flags(base, state);
    __imp__rex_sub_826352C8(ctx, base);
    LogState(base, "s80", state, value, before, caller);
}

extern "C" REX_FUNC(rex_sub_82637680) {
    const uint32_t state = ctx.r3.u32;
    const uint32_t caller = static_cast<uint32_t>(ctx.lr);
    const uint32_t before = Flags(base, state);
    __imp__rex_sub_82637680(ctx, base);
    LogState(base, "s100", state, 1, before, caller);
}

extern "C" REX_FUNC(rex_sub_82637738) {
    const uint32_t state = ctx.r3.u32;
    const uint32_t caller = static_cast<uint32_t>(ctx.lr);
    const uint32_t before = Flags(base, state);
    __imp__rex_sub_82637738(ctx, base);
    LogState(base, "s100", state, 0, before, caller);
}

extern "C" REX_FUNC(rex_sub_8268B770) {
    if (PlayerSaveEvent(base, ctx.r4.u32)) return;  // the pause menu's SAVE GAME
    if (!mc::log::mc.IsEnabled(rex::log::Level::kDebug)) {
        __imp__rex_sub_8268B770(ctx, base);
        return;
    }
    const std::string name = CString(base, ctx.r4.u32);
    const uint32_t arg = ctx.r5.u32;
    const uint32_t caller = static_cast<uint32_t>(ctx.lr);
    // One line per run of the same event, so a per-frame sender stays quiet.
    static thread_local std::string last;
    if (name != last) {
        last = name;
        MC_DEBUG("[uitrace] event '{}' arg {:08X} from {:08X}", name, arg, caller);
    }
    __imp__rex_sub_8268B770(ctx, base);
}

extern "C" REX_FUNC(rex_sub_822D4CC0) {
    const uint32_t object = ctx.r3.u32;
    MC_DEBUG("[uitrace] tournament request, object {:08X} state {} from {:08X}", object,
            Readable(object) ? Read32(base, object + 4) : 0, static_cast<uint32_t>(ctx.lr));
    __imp__rex_sub_822D4CC0(ctx, base);
}

extern "C" REX_FUNC(rex_sub_82641610) {
    const uint32_t form = ctx.r3.u32;
    MC_DEBUG("[uitrace] tournament form shown {} from {:08X}", StatePath(base, form),
            static_cast<uint32_t>(ctx.lr));
    __imp__rex_sub_82641610(ctx, base);
}
#endif  // REXGLUE_HAS_XEO3_TARGET
