// guest::Call hands a hook's own registers to the callee, and the purchase test the game asks about a part.
//   cmake --build <dir> --target larecomp_guest_call_test, then run it (exit 0 = passed).

#include <cstdint>
#include <cstdio>
#include <vector>

#include <rex/ppc/kernel_hook.h>

#include "larecomp_guest.h"
#include "mc_engine/hooks/part_bought.h"

static int g_failed = 0, g_checks = 0;
#define CHECK(x)                                               \
    do {                                                       \
        ++g_checks;                                            \
        if (!(x)) {                                            \
            ++g_failed;                                        \
            std::printf("FAILED line %d: %s\n", __LINE__, #x); \
        }                                                      \
    } while (0)

namespace {

PPCContext g_ctx{};
std::vector<uint8_t> g_memory(0x10000);

rex::ppc::BoundThread Bound() { return {&g_ctx, g_memory.data()}; }

uint32_t g_seen_r3, g_seen_r4;
int g_tests;

// Stands for sub_8238F838: the purchase bits of the category in r4.
void Bits(PPCContext& ctx, uint8_t*) {
    g_seen_r3 = ctx.r3.u32;
    g_seen_r4 = ctx.r4.u32;
    ctx.r3.u64 = ctx.r4.u32 == 35 ? 45 : ctx.r4.u32 == 5 ? 8 : 0;
}

// Stands for the game's test of the bit: every bit asked about is set.
void Test(PPCContext& ctx, uint8_t*) {
    ++g_tests;
    ctx.r3.u64 = ctx.r3.u32 == 0x1234 ? 1 : 0;
}

void Ask(uint32_t category, int32_t variant) {
    g_ctx.r3.u64 = 0x1234;
    g_ctx.r4.u64 = category;
    g_ctx.r5.s64 = variant;
    part_menu::AnswerBought(g_ctx, g_memory.data(), Bits, Test);
}

}  // namespace

int main() {
    static const rex::ppc::KernelHooks hooks{Bound};
    rex::ppc::SetKernelHooks(&hooks);
    g_ctx.r1.u64 = 0x8000;

    g_ctx.r3.u64 = 0x1234;
    g_ctx.r4.u64 = 35;
    g_ctx.r31.u64 = 77;
    const int32_t bits = larecomp::guest::Call<int32_t>(Bits, g_ctx.r3.u32, g_ctx.r4.u32);
    CHECK(bits == 45);
    CHECK(g_seen_r3 == 0x1234);
    CHECK(g_seen_r4 == 35);
    CHECK(g_ctx.r1.u32 == 0x8000);
    CHECK(g_ctx.r3.u32 == 0x1234);
    CHECK(g_ctx.r4.u32 == 35);
    CHECK(g_ctx.r31.u32 == 77);

    Ask(35, 3);  // a performance part
    CHECK(g_tests == 1 && g_ctx.r3.u32 == 1);
    Ask(35, 44);  // the last bit
    CHECK(g_tests == 2 && g_ctx.r3.u32 == 1);
    Ask(5, 0);  // the paint shop's fee
    CHECK(g_tests == 3 && g_ctx.r3.u32 == 1);
    Ask(35, 45);  // past the category's bits: not bought, the game is not asked
    CHECK(g_tests == 3 && g_ctx.r3.u32 == 0);

    rex::ppc::SetKernelHooks(nullptr);
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
