#ifndef REXGLUE_HAS_XEO3_TARGET
// ===========================================================================
// One log line for a crash in the game's animation trees (anim_node_check.h). It changes nothing: the game's function runs as it is.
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

#include "larecomp_guest.h"
#include "mc_engine/core/logging.h"
#include "mc_engine/hooks/anim_node_check.h"
#include "mc_engine/online/online_common.h"

namespace {

constexpr int kReports = 4;
constexpr uint32_t kNodeBytes = 52;  // the largest node seen made here (sub_82474C30)
std::atomic<int> g_reports{0};

std::optional<uint32_t> ReadWord(uint32_t address) {
    auto* runtime = REX_RUNTIME();
    auto* memory = runtime ? larecomp::guest::AddressSpace(runtime) : nullptr;
    if (!memory || address < 0x10000u || address > 0xFFFFFFFFu - 4u) return std::nullopt;
    auto* heap = memory->LookupHeap(address);
    if (!heap) return std::nullopt;
    const auto access = heap->QueryRangeAccess(address, address + 3u);
    if ((static_cast<uint32_t>(access) & static_cast<uint32_t>(rex::memory::PageAccess::kReadOnly)) == 0) return std::nullopt;
    return GuestRead32(memory, address);
}

std::string Words(uint32_t from, uint32_t bytes) {
    std::string out = std::format("{:08X}:", from);
    for (uint32_t at = 0; at < bytes; at += 4) {
        const auto word = ReadWord(from + at);
        out += word ? std::format(" {:08X}", *word) : std::string(" ????????");
    }
    return out;
}

}  // namespace

REX_EXTERN(__imp__rex_sub_8246AA78);

extern "C" REX_FUNC(rex_sub_8246AA78) {
    const uint32_t old_node = ctx.r3.u32;
    const uint32_t new_node = ctx.r4.u32;
    const auto read = [](uint32_t address) { return ReadWord(address); };
    // Called once per animation change, so the page lookups behind ReadWord cost nothing that shows.
    const mcla::hooks::AnimSwap state = mcla::hooks::CheckAnimSwap(read, old_node);
    if (state != mcla::hooks::AnimSwap::kSound && g_reports.fetch_add(1, std::memory_order_relaxed) < kReports) {
        const uint32_t tree = ReadWord(new_node + mcla::hooks::kAnimNodeTreeOffset).value_or(0);
        MC_ERROR("[anim-node] the node the game is replacing is not sound (state {}), called from {:08X}; please send this log to the developers",
                 static_cast<int>(state), static_cast<uint32_t>(ctx.lr));
        MC_ERROR("[anim-node] old {}", Words(old_node, kNodeBytes));
        MC_ERROR("[anim-node] new {}", Words(new_node, kNodeBytes));
        MC_ERROR("[anim-node] tree of the new {}", Words(tree, 48));
    }
    __imp__rex_sub_8246AA78(ctx, base);
}
#endif  // REXGLUE_HAS_XEO3_TARGET
