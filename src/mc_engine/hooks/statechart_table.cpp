// The game's side of statechart_table.h: before the loader makes a state, the table
// it stores the state's pointer in is made larger when that pointer would not fit.
#ifndef REXGLUE_HAS_XEO3_TARGET
#include <rex/ppc/recompiled_code.h>
#include <rex/ppc/context.h>
#include "larecomp_guest.h"
#include <rex/kernel/title_runtime.h>

#include <atomic>
#include <cstdint>
#include <cstring>

#include "hooks_internal.h"
#include "larecomp_log.h"
#include "statechart_table.h"

REX_EXTERN(__imp__rex_sub_8268D578);  // makes a state for the loader: table[count++] = state

namespace {

constexpr uint32_t kGuestMallocFn = 0x82130528;  // the heap the table came from

std::atomic<bool> g_no_memory_logged{false};

class GuestMemory {
public:
    explicit GuestMemory(uint8_t* base) : base_(base) {}
    uint32_t Read32(uint32_t at) const { return ReadGuestU32(base_, at); }
    void Write32(uint32_t at, uint32_t value) { WriteGuestU32(base_, at, value); }
    uint32_t Allocate(uint32_t bytes) const {
        auto* rt = REX_RUNTIME();
        PPCFunc* malloc_fn = rt ? rt->FindFunction(kGuestMallocFn).value_or(nullptr) : nullptr;
        return malloc_fn ? larecomp::guest::Call<uint32_t>(malloc_fn, bytes) : 0;
    }
    void Copy(uint32_t to, uint32_t from, uint32_t bytes) { std::memcpy(base_ + to, base_ + from, bytes); }

private:
    uint8_t* base_;
};

}  // namespace

extern "C" REX_FUNC(rex_sub_8268D578) {
    const uint32_t engine = ctx.r3.u32;
    if (engine) {
        GuestMemory memory(base);
        const uint32_t states = memory.Read32(engine + mc::statechart::kEngineCount);
        uint32_t bytes = 0;
        switch (mc::statechart::EnsureRoom(memory, engine, &bytes)) {
            case mc::statechart::Room::kGrown:
                LARECOMP_APP_INFO("[statechart] the loader's table of states was full at {} states, it has room for {} now",
                                  states, bytes / mc::statechart::kPointerBytes);
                break;
            case mc::statechart::Room::kNoMemory:
                // No state is made: the game would store its pointer past the table.
                if (!g_no_memory_logged.exchange(true))
                    LARECOMP_APP_ERROR("[statechart] the loader's table of states is full at {} states and the game has no "
                                       "memory to make it larger: the states from here on are left out", states);
                ctx.r3.u64 = 0;
                return;
            case mc::statechart::Room::kEnough:
                break;
        }
    }
    __imp__rex_sub_8268D578(ctx, base);
}

#endif  // REXGLUE_HAS_XEO3_TARGET
