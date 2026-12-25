// Eased UI transition containers that never finish: the camera stays on a map exit
// flight and the game looks soft locked.
//
// RE map (default.xex):
//
//   sub_82229AA0          UITransition container tick (Lean / Parallel), vfunc 188
//   transition +68        done (vfunc 552 reads it)
//   transition +71..+73   easing curve flags (ease in / ease out / both)
//   transition +76 / +88  duration / delay
//   transition +80        eased time handed to the children so far
//   transition +100       fixed step, 0 for the frame delta
//   transition +104       (raw time - delay) / duration
//   sub_826355A8          ticks the children with a step
//
// With easing on, the children do not get the frame delta: they get the increase of
// curve(+104) * (duration + delay). The three curves clamp at 1, so once the raw
// time passes the end that increase is zero for good, while the container only
// finishes when every child is done. A child that needs longer than its parent
// therefore never ends. Measured on Exiting_Map_GPS_SharpAngle: the parent lasts
// 1.9982 s, its spline child 2.0 s, and the child sat at 1.9982 s for minutes.
//
// Fix: once the curve has run out and the container is still not done, keep handing
// the children the real step. The container's next tick then finds them done and
// finishes through the game's own path. Nothing in the transition is rewritten.

#ifndef REXGLUE_HAS_XEO3_TARGET
#include "settings/larecomp_settings.h"
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>

#include <cstdint>
#include <cstring>
#include <string>

#include "mc_engine/core/logging.h"
#include "transition_time.h"

REX_EXTERN(__imp__rex_sub_82229AA0);  // UITransition container tick
REX_EXTERN(rex_sub_826355A8);         // UITransition: tick the children

namespace {

constexpr uint32_t kName      = 20;
constexpr uint32_t kDone      = 68;
constexpr uint32_t kForceDone = 69;
constexpr uint32_t kEasing    = 71;  // three bytes
constexpr uint32_t kDuration  = 76;
constexpr uint32_t kFixedStep = 100;
constexpr uint32_t kProgress  = 104;

float ReadF32(const uint8_t* base, uint32_t addr) {
    const uint32_t bits = (uint32_t(base[addr + 0]) << 24) | (uint32_t(base[addr + 1]) << 16) |
                          (uint32_t(base[addr + 2]) << 8) | uint32_t(base[addr + 3]);
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

bool CurveRanOut(const uint8_t* base, uint32_t transition) {
    if (base[transition + kDone] || base[transition + kForceDone]) return false;
    if (!(base[transition + kEasing] | base[transition + kEasing + 1] | base[transition + kEasing + 2]))
        return false;
    return ReadF32(base, transition + kProgress) >= 1.0f;
}

std::string Name(const uint8_t* base, uint32_t transition) {
    const uint32_t p = (uint32_t(base[transition + kName]) << 24) | (uint32_t(base[transition + kName + 1]) << 16) |
                       (uint32_t(base[transition + kName + 2]) << 8) | uint32_t(base[transition + kName + 3]);
    if (!p) return "<unnamed>";
    const char* s = reinterpret_cast<const char*>(base + p);
    return std::string(s, strnlen(s, 64));
}

}  // namespace

extern "C" REX_FUNC(rex_sub_82229AA0) {
    const uint32_t transition = ctx.r3.u32;
    const double dt = ctx.f1.f64;
    __imp__rex_sub_82229AA0(ctx, base);
    if (!transition || !larecomp::settings::warp_transition_fix.Get()) return;
    if (!CurveRanOut(base, transition)) return;

    const float fixed = ReadF32(base, transition + kFixedStep);
    // One line per run of the same transition.
    static thread_local uint32_t last = 0;
    if (transition != last) {
        last = transition;
        MC_INFO("[uitransition] '{}' ({:08X}, {:.4f}s) ran out of curve with children unfinished -- "
                "running them on",
                Name(base, transition), transition, ReadF32(base, transition + kDuration));
    }
    ctx.r3.u64 = transition;
    ctx.f1.f64 = fixed != 0.0f ? static_cast<double>(fixed) : dt;
    rex_sub_826355A8(ctx, base);
}

// Rounds a transition's duration or delay (sub_822290D8 and sub_82229100 are the only callers): f1 in
// and out, in seconds. The game's own rounding takes the current update's length (transition_time.h).
extern "C" REX_FUNC(rex_sub_82229060) {
    ctx.f1.f64 = static_cast<double>(mc::ui::WholeConsoleUpdates(static_cast<float>(ctx.f1.f64)));
}
#endif  // REXGLUE_HAS_XEO3_TARGET
