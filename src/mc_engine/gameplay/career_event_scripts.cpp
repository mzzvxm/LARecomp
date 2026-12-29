// The career's mission event scripts: one of each, however many times the save is loaded.
//
// How the game does it:
//   A mission that enters a state sends an event, and sub_826D3910 starts the script of that event under
//   Game/Career/CareerSetup. The save keeps the list of what runs there, and loading it (sub_826C0E08) starts the whole
//   list again. But loading also puts every mission back in its state, which sends the event again: a script that was
//   still waiting (a call that waits for room in the phone) comes back from the list and from the event. Every load
//   adds one more, and the save keeps them all.
//
//   The game has 145 script stacks of 1500 and about 125 in use. With some twenty copies none is left, the scene
//   at the start of a race can't start its script, and nobody tells the camera that the scene is ready: it stays in
//   the air over the city and the race never starts.
//
// The list skips a live copy only when the saved arguments match. Mission events start
// without arguments and check the name under their own parent.
#ifndef REXGLUE_HAS_XEO3_TARGET
#include <cstdint>
#include <cstring>

#include <rex/ppc/context.h>

#include "larecomp_guest.h"
#include "larecomp_log.h"

namespace {

constexpr uint32_t kCareer = 0x8286D8DC;       // the career object
constexpr uint32_t kCareerScripts = 436;       // Game/Career/CareerSetup, parent of the scripts the save keeps
constexpr uint32_t kThreads = 0x828DA3C8;      // table of script threads
constexpr uint32_t kThreadCount = 0x828DA3CC;  // u16

// A script in the tree.
constexpr uint32_t kNodeNext = 4;
constexpr uint32_t kNodeChild = 8;
constexpr uint32_t kNodeThread = 16;
constexpr uint32_t kNodeName = 28;

// A script thread.
constexpr uint32_t kThreadId = 4;
constexpr uint32_t kThreadState = 12;
constexpr uint32_t kThreadEnded = 2;

constexpr uint32_t kMaxNodes = 1000;  // the walk ends even on a broken list
constexpr uint32_t kMaxName = 256;    // what the game itself copies of a name

uint32_t Load32(const uint8_t* base, uint32_t address) {
    uint32_t value;
    std::memcpy(&value, base + address, sizeof(value));
    return __builtin_bswap32(value);
}

uint8_t Lower(uint8_t c) { return c >= 'A' && c <= 'Z' ? uint8_t(c + ('a' - 'A')) : c; }

// Script names are paths, and the game writes the same one with different capitals.
bool SameName(const uint8_t* base, uint32_t a, uint32_t b) {
    for (uint32_t i = 0; i < kMaxName; ++i) {
        const uint8_t ca = Lower(base[a + i]);
        if (ca != Lower(base[b + i])) return false;
        if (!ca) return true;
    }
    return true;
}

bool ThreadRuns(const uint8_t* base, uint32_t id, uint32_t args, uint32_t bytes) {
    const uint32_t table = Load32(base, kThreads);
    if (!id || !table) return false;
    const uint32_t count = Load32(base, kThreadCount) >> 16;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t thread = Load32(base, table + 4 * i);
        if (!thread || Load32(base, thread + kThreadId) != id) continue;
        if (Load32(base, thread + kThreadState) == kThreadEnded) return false;
        if (!bytes) return true;
        // The save includes the declared arguments even when the event used
        // defaults. Compare the same range the save writer copies.
        const uint32_t stack = Load32(base, thread + 80);
        const uint32_t words = Load32(base, thread + 64);
        const uint32_t first = Load32(base, thread + 92);
        if (!stack || !args || bytes != Load32(base, thread + 88) || first >= words ||
            bytes > uint64_t(words - first) * 4) return false;
        return std::memcmp(base + stack + 4ull * first, base + args, bytes) == 0;
    }
    return false;
}

bool RunsUnder(const uint8_t* base, uint32_t parent, uint32_t name, uint32_t args = 0, uint32_t bytes = 0) {
    if (!parent || !name) return false;
    uint32_t node = Load32(base, parent + kNodeChild);
    for (uint32_t i = 0; node && i < kMaxNodes; ++i, node = Load32(base, node + kNodeNext)) {
        const uint32_t node_name = Load32(base, node + kNodeName);
        if (node_name && SameName(base, node_name, name) &&
            ThreadRuns(base, Load32(base, node + kNodeThread), args, bytes)) return true;
    }
    return false;
}

}  // namespace

// 0x826C1440 and 0x826C1568 in sub_826C0E08: the save starts one script of its list. r3 = name, r4 = parent, r6/r7 = arguments and size.
// True: it already runs, go on to the next one.
bool CareerScripts_LoadRepeated(PPCRegister& r3, PPCRegister& r4, PPCRegister& r6, PPCRegister& r7) {
    const uint8_t* base = larecomp::guest::Membase();
    if (!base || !RunsUnder(base, r4.u32, r3.u32, r6.u32, r7.u32)) return false;
    LARECOMP_APP_INFO("[career] {} already runs, the save's copy stays out", reinterpret_cast<const char*>(base + r3.u32));
    return true;
}

// 0x826D3A94 in sub_826D3910: an event starts a script the save keeps. r3 = name. True: it already runs.
bool CareerScripts_EventRepeated(PPCRegister& r3) {
    const uint8_t* base = larecomp::guest::Membase();
    if (!base) return false;
    const uint32_t career = Load32(base, kCareer);
    if (!career || !RunsUnder(base, Load32(base, career + kCareerScripts), r3.u32)) return false;
    LARECOMP_APP_INFO("[career] {} already runs, the event starts no other", reinterpret_cast<const char*>(base + r3.u32));
    return true;
}

#else
#include <rex/ppc/context.h>
bool CareerScripts_LoadRepeated(PPCRegister&, PPCRegister&, PPCRegister&, PPCRegister&) { return false; }
bool CareerScripts_EventRepeated(PPCRegister&) { return false; }
#endif
