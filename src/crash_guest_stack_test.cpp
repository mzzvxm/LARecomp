// A check that needs no game: the guest call chain read from a thread's registers (crash_guest_stack.h).
// Build: cmake --build <build dir> --target larecomp_crash_guest_stack_test, then run it; exit 0 = passed.
//
// The guest's memory is a table of words laid out as the translated code lays a frame: the word at the stack pointer is the back chain,
// and the caller's return address is saved 8 bytes below that back chain.

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "crash_guest_stack.h"

using larecomp::crash::FormatGuestName;
using larecomp::crash::FunctionHolding;
using larecomp::crash::GuestCodeRange;
using larecomp::crash::WalkGuestStack;
using Memory = std::map<uint32_t, uint32_t>;
using Addresses = std::vector<uint32_t>;

namespace {

int g_checks = 0;
int g_failed = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        ++g_checks;                                                     \
        if (!(cond)) {                                                  \
            ++g_failed;                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        }                                                               \
    } while (0)

// What a reader that fails leaves in the word it was given. The game's reader leaves it alone; a walk must not depend on that.
uint32_t g_left_behind = 0;

bool Read(void* user, uint32_t address, uint32_t* value) {
    const Memory& memory = *static_cast<const Memory*>(user);
    const auto it = memory.find(address);
    if (it == memory.end()) {
        *value = g_left_behind;
        return false;
    }
    *value = it->second;
    return true;
}

// Frames at 0x70000100 (entered from 0x82002008), 0x70000200 (entered from 0x82003010) and 0x70000300 (the thread's first, no caller).
Memory ThreeFrames() {
    return {{0x70000100, 0x70000200}, {0x700001F8, 0x82002008}, {0x70000200, 0x70000300}, {0x700002F8, 0x82003010}, {0x70000300, 0}};
}

Addresses Walk(const Memory& memory, size_t cap = 16) {
    Addresses out(cap);
    out.resize(WalkGuestStack(&Read, const_cast<Memory*>(&memory), 0x70000100, GuestCodeRange{0x82000000, 0x83000000}, out.data(), cap));
    return out;
}

}  // namespace

int main() {
    // The return address saved in each frame up the chain; a short output keeps the innermost frames.
    CHECK((Walk(ThreeFrames()) == Addresses{0x82002008, 0x82003010}));
    CHECK((Walk(ThreeFrames(), 1) == Addresses{0x82002008}));
    CHECK(Walk(ThreeFrames(), 0).empty());

    // A back chain that does not rise ends the walk (no loop on a damaged stack), and neither does one that jumps further than a stack is long.
    for (const uint32_t back : {0x70000200u, 0x700000F0u}) {
        Memory m = ThreeFrames();
        m[0x70000200] = back;
        CHECK((Walk(m) == Addresses{0x82002008}));
    }
    Memory far = ThreeFrames();
    far[0x70000100] = 0x70000100 + larecomp::crash::kMaxGuestFrameStep + 8;
    far[far[0x70000100] - 8] = 0x82009000;  // readable and in the code: only the step limit stops it
    CHECK(Walk(far).empty());

    // A word that cannot be read, or a saved address outside the code (or not a multiple of four), ends the walk.
    Memory unreadable = ThreeFrames();
    unreadable.erase(0x700001F8);
    CHECK(Walk(unreadable).empty());
    CHECK(Walk(Memory{}).empty());

    // A failed read ends the walk whatever the reader left in the word: here the word is a plausible value that would let the walk go on.
    Memory no_back = ThreeFrames();
    no_back.erase(0x70000100);
    g_left_behind = 0x70000200;
    CHECK(Walk(no_back).empty());
    g_left_behind = 0x82004000;
    CHECK(Walk(unreadable).empty());
    g_left_behind = 0;
    for (const uint32_t saved : {0x70001000u, 0xCDCDCDCDu, 0x82003012u}) {
        Memory not_code = ThreeFrames();
        not_code[0x700002F8] = saved;
        CHECK((Walk(not_code) == Addresses{0x82002008}));
    }

    // The function that holds an address is the greatest start at or below it, with the starts in any order.
    const Addresses starts = {0x82003000, 0x82001000, 0x82002000};
    const auto start_of = [](uint32_t s) { return s; };
    uint32_t start = 0;
    CHECK(FunctionHolding(starts.begin(), starts.end(), start_of, 0x82002ABC, 0x10000, &start) && start == 0x82002000);
    CHECK(FunctionHolding(starts.begin(), starts.end(), start_of, 0x82002000, 0x10000, &start) && start == 0x82002000);
    CHECK(FunctionHolding(starts.begin(), starts.end(), start_of, 0x82003FFC, 0x10000, &start) && start == 0x82003000);
    CHECK(!FunctionHolding(starts.begin(), starts.end(), start_of, 0x82000FFC, 0x10000, &start));  // below the first start
    CHECK(!FunctionHolding(starts.begin(), starts.end(), start_of, 0x82040000, 0x10000, &start));  // far past the last one
    CHECK(!FunctionHolding(starts.begin(), starts.begin(), start_of, 0x82002ABC, 0x10000, &start));  // no table

    // The name of an address: the start and the offset in hex; "far" from a distance of kGuestNameFar; none outside the reach or below the table.
    {
        const Addresses table = {0x82010000, 0x82001000, 0x82002000};
        const auto name = [&table](uint32_t address, size_t size = 128) {
            std::string text(size, '\0');
            FormatGuestName(text.data(), text.size(), table.begin(), table.end(), [](uint32_t s) { return s; }, address);
            return std::string(text.c_str());
        };
        CHECK(name(0x82001004) == "sub_82001000+0x4");
        CHECK(name(0x82002ABC) == "sub_82002000+0xABC");
        CHECK(name(0x82005FFC) == "sub_82002000+0x3FFC");  // just under the far mark: no note
        const std::string far_text = name(0x82006000);       // exactly at it
        CHECK(far_text.rfind("sub_82002000+0x4000 (far: ", 0) == 0 && far_text.size() < larecomp::crash::kGuestNameBuffer);  // and fits the report's buffer
        CHECK(name(0x82010004) == "sub_82010000+0x4");  // a start of its own again
        CHECK(name(0x82000FFC) == "no translated function holds it");  // below the table
        CHECK(name(0x82060000) == "no translated function holds it");  // past the reach of the last start
        CHECK(name(0x82006000, 20) == "sub_82002000+0x4000");          // a short buffer is cut and ended
    }

    if (g_failed) {
        std::printf("%d of %d checks failed\n", g_failed, g_checks);
        return 1;
    }
    std::printf("crash_guest_stack_test: %d checks passed\n", g_checks);
    return 0;
}
