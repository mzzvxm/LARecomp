// The game's side of statechart_table.h: before the loader makes a state, and before the
// pause menu stores one it made by hand, the table the pointer goes in is made larger when
// that pointer would not fit. When it cannot be, no state is made.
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
constexpr uint32_t kGuestFreeFn = 0x82130588;    // and its free

std::atomic<bool> g_no_memory_logged{false};
std::atomic<bool> g_overfull_logged{false};

// A guest function of one argument, called from here; 0 when the dispatcher does not know it.
uint32_t CallGuest(uint32_t address, uint32_t argument) {
    auto* rt = REX_RUNTIME();
    PPCFunc* fn = rt ? rt->FindFunction(address).value_or(nullptr) : nullptr;
    return fn ? larecomp::guest::Call<uint32_t>(fn, argument) : 0;
}

class GuestMemory {
public:
    explicit GuestMemory(uint8_t* base, uint32_t construct_fn = 0, uint32_t vtable = 0)
        : base_(base), construct_fn_(construct_fn), vtable_(vtable) {}
    uint32_t Read32(uint32_t at) const { return ReadGuestU32(base_, at); }
    void Write32(uint32_t at, uint32_t value) { WriteGuestU32(base_, at, value); }
    uint32_t Allocate(uint32_t bytes) const { return CallGuest(kGuestMallocFn, bytes); }
    void Free(uint32_t block) const { CallGuest(kGuestFreeFn, block); }
    void Copy(uint32_t to, uint32_t from, uint32_t bytes) { std::memcpy(base_ + to, base_ + from, bytes); }
    // What the class factory makes of a UIMenu: the UI object's constructor, then the UIMenu vtable.
    void ConstructMenuState(uint32_t state) {
        CallGuest(construct_fn_, state);
        Write32(state, vtable_);
    }

private:
    uint8_t* base_;
    uint32_t construct_fn_;
    uint32_t vtable_;
};

// What EnsureRoom did, in the log. `states` is the count it saw.
void Report(mc::statechart::Room room, uint32_t states, uint32_t bytes) {
    switch (room) {
        case mc::statechart::Room::kGrown:
            LARECOMP_APP_INFO("[statechart] the loader's table of states was full at {} states, it has room for {} now",
                              states, bytes / mc::statechart::kPointerBytes);
            break;
        case mc::statechart::Room::kNoMemory:
            if (!g_no_memory_logged.exchange(true))
                LARECOMP_APP_ERROR("[statechart] the loader's table of states is full at {} states and the game has no "
                                   "memory to make it larger: the states from here on are left out", states);
            break;
        case mc::statechart::Room::kOverfull:
            if (!g_overfull_logged.exchange(true))
                LARECOMP_APP_ERROR("[statechart] the loader's table of states holds fewer than the {} states it counts: "
                                   "it was written past before this, and no more states are made", states);
            break;
        case mc::statechart::Room::kEnough:
            break;
    }
}

}  // namespace

namespace mc::statechart {

uint32_t MakeMenuStateInEngine(uint32_t engine, uint32_t construct_fn, uint32_t vtable, uint32_t* index) {
    uint8_t* base = larecomp::guest::Membase();
    if (!base || !engine) return 0;
    GuestMemory memory(base, construct_fn, vtable);
    const uint32_t states = memory.Read32(engine + kEngineCount);
    Room room = Room::kEnough;
    uint32_t bytes = 0;
    const uint32_t state = MakeMenuState(memory, engine, index, &room, &bytes);
    Report(room, states, bytes);
    return state;
}

}  // namespace mc::statechart

extern "C" REX_FUNC(rex_sub_8268D578) {
    const uint32_t engine = ctx.r3.u32;
    if (engine) {
        GuestMemory memory(base);
        const uint32_t states = memory.Read32(engine + mc::statechart::kEngineCount);
        mc::statechart::Room room = mc::statechart::Room::kEnough;
        uint32_t bytes = 0;
        const bool go_on = mc::statechart::RoomForGameStore(memory, engine, &room, &bytes);
        Report(room, states, bytes);
        if (!go_on) {
            // No state is made: the game would store its pointer past the table. Its caller
            // gets a null state (see statechart_table.h for what each caller does with it).
            ctx.r3.u64 = 0;
            return;
        }
    }
    __imp__rex_sub_8268D578(ctx, base);
}

#endif  // REXGLUE_HAS_XEO3_TARGET
