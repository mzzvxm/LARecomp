// Guest words: big-endian, aligned and unaligned, and never half of one value and half of another.
//   cmake --build <dir> --target larecomp_guest_words_test, then run it (exit 0 = passed).
// Or by hand: clang++ -std=c++20 -O2 -I src src/guest_words_test.cpp -o guest_words_test

#include <atomic>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>

#include "guest_words.h"
#include "mc_engine/hooks/hooks_internal.h"

namespace be = larecomp::be;

static int g_failed = 0, g_checks = 0;
#define CHECK(x)                                               \
    do {                                                       \
        ++g_checks;                                            \
        if (!(x)) {                                            \
            ++g_failed;                                        \
            std::printf("FAILED line %d: %s\n", __LINE__, #x); \
        }                                                      \
    } while (0)

// What the bytes say, one at a time: the answer every load and store has to give.
static uint64_t Bytes(const uint8_t* p, int n) {
    uint64_t v = 0;
    for (int i = 0; i < n; ++i) v = (v << 8) | p[i];
    return v;
}

static void TestEveryAlignment() {
    alignas(16) uint8_t memory[48];
    for (uint32_t at = 0; at < 16; ++at) {
        for (int i = 0; i < 48; ++i) memory[i] = uint8_t(0x81 + 7 * i);
        const uint8_t* p = memory + at;
        CHECK(be::Load16(p) == Bytes(p, 2));
        CHECK(be::Load32(p) == Bytes(p, 4));
        CHECK(be::Load64(p) == Bytes(p, 8));
        CHECK(std::bit_cast<uint32_t>(be::LoadF32(p)) == Bytes(p, 4));
        CHECK(std::bit_cast<uint64_t>(be::LoadF64(p)) == Bytes(p, 8));
        CHECK(ReadGuestU32(memory, at) == Bytes(p, 4));
        CHECK(std::bit_cast<uint32_t>(ReadGuestF32(memory, at)) == Bytes(p, 4));

        // A store writes its own bytes and no other.
        const auto stored = [&](int n, uint64_t value) {
            bool ok = Bytes(memory + at, n) == value;
            for (int i = 0; i < 48; ++i)
                if (i < int(at) || i >= int(at) + n) ok = ok && memory[i] == 0xEE;
            std::memset(memory, 0xEE, sizeof(memory));
            return ok;
        };
        std::memset(memory, 0xEE, sizeof(memory));
        be::Store16(memory + at, 0x1234);
        CHECK(stored(2, 0x1234));
        be::Store32(memory + at, 0x70F2DFE0u);
        CHECK(stored(4, 0x70F2DFE0u));
        be::Store64(memory + at, 0x0102030405060708ull);
        CHECK(stored(8, 0x0102030405060708ull));
        be::StoreF32(memory + at, 1.5f);
        CHECK(stored(4, 0x3FC00000u));
        be::StoreF64(memory + at, -2.0);
        CHECK(stored(8, 0xC000000000000000ull));
        WriteGuestU32(memory, at, 0xBCF2DFE0u);
        CHECK(stored(4, 0xBCF2DFE0u));
        WriteGuestF32(memory, at, 1.5f);
        CHECK(stored(4, 0x3FC00000u));
    }
}

// Issue 148: a pointer changing between a stack address and a heap one must only ever read as one of the two.
static void TestNoHalfWords() {
    alignas(16) static uint8_t memory[16];
    constexpr uint32_t kStack = 0x70F2A000u, kHeap = 0xBCF2DFE0u;
    WriteGuestU32(memory, 4, kHeap);
    std::atomic<bool> stop{false};
    std::thread writer([&] {
        while (!stop.load(std::memory_order_relaxed)) {
            WriteGuestU32(memory, 4, kStack);
            WriteGuestU32(memory, 4, kHeap);
        }
    });
    long mixed = 0;
    for (long i = 0; i < 20'000'000; ++i) {
        const uint32_t v = ReadGuestU32(memory, 4);
        // The same shape as the menu mouse's: a range test on the value, then its use.
        if (v >= 0x10000u && v < 0xC0000000u && v != kStack && v != kHeap) ++mixed;
    }
    stop = true;
    writer.join();
    CHECK(mixed == 0);
    if (mixed) std::printf("%ld mixed reads\n", mixed);
}

int main() {
    TestEveryAlignment();
    TestNoHalfWords();
    std::printf("guest_words_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
