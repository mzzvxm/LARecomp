#pragma once
//
// The guest's return addresses, read from a thread's stack.
//
// A guest thread runs translated functions on the host's stack, so the host frames of a crash report say little: they show the same few
// translated functions over and over, and a build's names file (crash_symtab.h) is only good for the build that made it. The guest has its own
// call chain, and it tells which game function was running. Each translated function that saves its own link register writes the return address
// of its caller at -8 from the stack pointer it entered with (word write to r1-8 before `stack allocation to r1-N`), which is the word just below its
// back-chain pointer. A function that enters through the register-save helper (return address save in r12 then call to __savegprlr_N) never writes that word in the
// translated build: its return address is a host local, and the word holds whatever the stack held before. The chain read from the stack can
// therefore end early or hold an old address. The thread's link register is a different thing: the return address of the last `bl` or `indirect call`
// translated code made on the thread. It is the call site of a bad indirect call made with `indirect call`; it is an earlier call when a host hook made
// the call or a tail jump through `ctr` did (a virtual-call thunk). A report shows the two apart.
//
// WalkGuestStack follows the chain from r1. It reads guest memory through a function the caller gives (the game reads it with ReadProcessMemory,
// which fails on an unmapped page instead of faulting inside a crash handler), stops at the first word that cannot be read or does not look like a
// frame, and never loops. FunctionHolding names an address after the function that holds it. Nothing here knows the game or the SDK, so a test
// program can run it.
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace larecomp::crash {

// Reads the big-endian word at a guest address into host order; false when the address cannot be read.
using GuestReader = bool (*)(void* user, uint32_t address, uint32_t* value);

struct GuestCodeRange {
    uint32_t begin = 0;
    uint32_t end = 0;
    bool Holds(uint32_t address) const { return address >= begin && address < end && (address & 3) == 0; }
};

// A guest stack is a few hundred KiB at most; a back chain that jumps further than this is not a frame.
inline constexpr uint32_t kMaxGuestFrameStep = 0x100000;

// Writes the return addresses saved in each frame up the back chain from `r1`, innermost first, into out[0..n) (at most `cap`) and returns n.
// The walk ends at a back chain that does not rise (or rises by more than kMaxGuestFrameStep), at a word that cannot be read, and at a saved
// address outside `code`.
inline size_t WalkGuestStack(GuestReader read, void* user, uint32_t r1, GuestCodeRange code, uint32_t* out, size_t cap) {
    size_t n = 0;
    uint32_t sp = r1;
    while (n < cap) {
        uint32_t back = 0;
        if (!read(user, sp, &back)) break;
        if (back <= sp || back - sp > kMaxGuestFrameStep) break;
        uint32_t saved = 0;
        if (!read(user, back - 8, &saved) || !code.Holds(saved)) break;
        out[n++] = saved;
        sp = back;
    }
    return n;
}

// The start of the function that holds `address`: the greatest start at or below it among the starts that `start_of` gives for each of
// [first, last). The starts need not be in order. False when none is at or below the address, or when it is more than `reach` bytes past it
// (a function is not that long, so the address is in code the table does not hold).
template <typename Iterator, typename StartOf>
inline bool FunctionHolding(Iterator first, Iterator last, StartOf start_of, uint32_t address, uint32_t reach, uint32_t* start) {
    bool found = false;
    uint32_t best = 0;
    for (Iterator it = first; it != last; ++it) {
        const uint32_t s = start_of(*it);
        if (s <= address && (!found || s > best)) {
            best = s;
            found = true;
        }
    }
    if (!found || address - best > reach) return false;
    *start = best;
    return true;
}

// How far below an address the table is looked in, and how far past a start a name is marked far (the table holds translated functions only).
inline constexpr uint32_t kGuestNameReach = 0x40000;
inline constexpr uint32_t kGuestNameFar = 0x4000;
inline constexpr size_t kGuestNameBuffer = 112;  // the size the report gives FormatGuestName: the longest name fits

// Writes the name of the function that holds `address` into out[0..size), always ending it: "sub_82692440+0x3A4" (the start and the offset in hex),
// the same with " (far: ...)" when the offset is kGuestNameFar or more, and "no translated function holds it" when no start is within kGuestNameReach.
template <typename Iterator, typename StartOf>
inline void FormatGuestName(char* out, size_t size, Iterator first, Iterator last, StartOf start_of, uint32_t address) {
    uint32_t start = 0;
    if (!FunctionHolding(first, last, start_of, address, kGuestNameReach, &start)) {
        std::snprintf(out, size, "no translated function holds it");
        return;
    }
    const uint32_t distance = address - start;
    std::snprintf(out, size, "sub_%08X+0x%X%s", static_cast<unsigned>(start), static_cast<unsigned>(distance),
                  distance >= kGuestNameFar ? " (far: the nearest translated function start below it, which may not hold it)" : "");
}

}  // namespace larecomp::crash
