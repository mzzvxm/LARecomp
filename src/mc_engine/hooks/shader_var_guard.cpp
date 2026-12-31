#ifndef REXGLUE_HAS_XEO3_TARGET
// ===========================================================================
// A guard, not a repair of the cause: the driver draw's shader variable calls are skipped when the car's shader group cannot be walked
// (shader_var_guard.h), and the log says what was found. Calls from anywhere else run as they are.
// ===========================================================================

#include <atomic>
#include <cstdint>
#include <format>
#include <optional>
#include <string>

#include <rex/kernel/guest_memory.h>
#include <rex/memory/virtual_memory.h>
#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>
#include <rex/kernel/title_runtime.h>

#include "../../guest_words.h"
#include "larecomp_guest.h"
#include "mc_engine/core/logging.h"
#include "mc_engine/hooks/shader_var_guard.h"
#include "settings/larecomp_settings.h"

namespace {

std::atomic<uint32_t> g_skipped{0};
std::atomic<uint32_t> g_driver_calls{0};

// Pages this thread has found readable, so that the memory manager is asked once per page and not once per word. A page given back since would
// be taken for readable, which is no worse than the game's own read of it. Page 0 is never mapped, so 0 marks an empty place.
thread_local uint32_t t_readable[64];

// Reads guest words.
struct Reader {
    uint8_t* base;
    rex::kernel::GuestAddressSpace* memory;

    std::optional<uint32_t> operator()(uint32_t address) {
        if (address < 0x10000u || (address & 3u) != 0) return std::nullopt;
        const uint32_t page = address & ~0xFFFu;
        uint32_t& known = t_readable[(address >> 12) & 63u];
        if (known != page) {
            auto* heap = memory->LookupHeap(address);
            if (!heap) return std::nullopt;
            const auto access = heap->QueryRangeAccess(address, address + 3u);
            if ((static_cast<uint32_t>(access) & static_cast<uint32_t>(rex::memory::PageAccess::kReadOnly)) == 0) {
                return std::nullopt;
            }
            known = page;
        }
        return larecomp::be::Load32(base + address);
    }
};

void Note(Reader& read, uint32_t lr, uint32_t group, uint32_t var, const mcla::hooks::ShaderVarCheck& check) {
    const uint32_t n = ++g_skipped;
    if (n > 4 && n % 1000 != 0) return;
    std::string words;
    for (uint32_t at = 0; at < 64; at += 4) {
        const auto word = read(group + at);
        words += word ? std::format(" {:08X}", *word) : std::string(" ????????");
    }
    MC_ERROR("[driver-draw] the car's shader data is not sound ({} at {:08X} holds {:08X}): variable {} of group {:08X} is not set "
             "(caller {:08X}, {} skipped so far); group:{}. Please send this log to the developers",
             mcla::hooks::ShaderVarCallName(check.result), check.at, check.value, var, group, lr, n, words);
}

// True when the setter may run.
bool Sound(PPCContext& ctx, uint8_t* base) {
    auto* runtime = REX_RUNTIME();
    auto* memory = runtime ? larecomp::guest::AddressSpace(runtime) : nullptr;
    if (!memory) return true;
    Reader read{base, memory};
    const uint32_t group = ctx.r3.u32;
    const uint32_t var = ctx.r4.u32;
    const mcla::hooks::ShaderVarCheck check = mcla::hooks::CheckShaderVarCall(read, group, var);
    if (check.result == mcla::hooks::ShaderVarCall::kSound) return true;
    Note(read, static_cast<uint32_t>(ctx.lr), group, var, check);
    return false;
}

void Call(PPCContext& ctx, uint8_t* base, void (*original)(PPCContext&, uint8_t*)) {
    if (!mcla::hooks::IsDriverDrawCaller(static_cast<uint32_t>(ctx.lr))) {
        original(ctx, base);
        return;
    }
    // Test: from the 600th call on, this many calls see the crash's word in the variable's entry; it is put back afterwards.
    uint32_t planted_at = 0;
    uint32_t planted_over = 0;
    const int32_t plant = larecomp::settings::mcla_test_bad_shader_var.Get();
    if (plant > 0 && ctx.r4.u32 != 0) {
        const uint32_t call = ++g_driver_calls;
        if (call >= 600 && call < 600u + static_cast<uint32_t>(plant)) {
            const uint32_t vars = larecomp::be::Load32(base + ctx.r3.u32 + mcla::hooks::kShaderGroupVars);
            planted_at = vars + (ctx.r4.u32 - 1) * 8u;
            planted_over = larecomp::be::Load32(base + planted_at);
            larecomp::be::Store32(base + planted_at, 0x0BBFA3EEu);
            MC_ERROR("[driver-draw] test: variable {} of group {:08X} planted bad (call {})", ctx.r4.u32, ctx.r3.u32, call);
        }
    }
    if (!larecomp::settings::mcla_fix_shader_var_guard.Get() || Sound(ctx, base)) original(ctx, base);
    if (planted_at != 0) larecomp::be::Store32(base + planted_at, planted_over);
}

}  // namespace

#define MCLA_SHADER_VAR_SETTER(address)                                 \
    REX_EXTERN(__imp__rex_sub_##address);                               \
    extern "C" REX_FUNC(rex_sub_##address) {                            \
        Call(ctx, base, &__imp__rex_sub_##address);                     \
    }

MCLA_SHADER_VAR_SETTER(82192710)
MCLA_SHADER_VAR_SETTER(821928D0)
MCLA_SHADER_VAR_SETTER(82192960)
MCLA_SHADER_VAR_SETTER(82192A88)
MCLA_SHADER_VAR_SETTER(82192BB0)

#endif  // REXGLUE_HAS_XEO3_TARGET
