// own_hardtop_rules.h over a small stand-in for guest memory.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "own_hardtop_rules.h"

using namespace larecomp::own_hardtop;

namespace {

int checks = 0, failures = 0;

#define CHECK(condition)                                        \
    do {                                                        \
        ++checks;                                               \
        if (!(condition)) {                                     \
            ++failures;                                         \
            std::printf("FAIL line %d: %s\n", __LINE__, #condition); \
        }                                                       \
    } while (0)

// The pointer to the loader table sits at its guest address, so the stand-in
// reaches past it.
constexpr uint32_t kSize = 0x82880000u;
constexpr uint32_t kSlot0 = 0x10000, kSlot1 = 0x12000;
constexpr uint32_t kManagerAt = 0x20000, kLocal = 0x21000, kOther = 0x22000;
constexpr uint32_t kLocalLive = 0x30000, kLocalNext = 0x32000, kOtherLive = 0x34000;

uint8_t* g_base = nullptr;

void Write32(uint32_t at, uint32_t value) {
    for (int i = 0; i < 4; ++i) g_base[at + i] = uint8_t(value >> (24 - 8 * i));
}

void Car(uint32_t config, const char* model, uint8_t roof) {
    std::memset(g_base + config, 0, kConfigSize);
    std::strcpy(reinterpret_cast<char*>(g_base + config + kModelName), model);
    g_base[config + kRoofByte] = roof;
}

bool Take(uint32_t config) {
    return Remove(g_base, config, 2, [](uint32_t slot) { return slot == 0 ? kSlot0 : kSlot1; });
}

}  // namespace

int main() {
    // Only the touched pages of this are ever backed by memory.
    const std::unique_ptr<uint8_t, void (*)(void*)> memory(static_cast<uint8_t*>(std::calloc(kSize, 1)), std::free);
    g_base = memory.get();
    if (!g_base) {
        std::printf("FAIL: no memory for the stand-in\n");
        return 1;
    }
    Write32(kCarManager, kManagerAt);
    Write32(kManagerAt + 4 * 2, kLocal);
    Write32(kManagerAt + 4 * 3, kOther);
    Write32(kLocal + kLoaderPlayer, 0);
    Write32(kLocal + kLoaderConfig, kLocalLive);
    Write32(kLocal + kLoaderNextConfig, kLocalNext);
    Write32(kOther + kLoaderPlayer, 1);
    Write32(kOther + kLoaderConfig, kOtherLive);

    // The player's own: a garage slot, the live config, the one being staged.
    for (const uint32_t own : {kSlot0, kSlot1, kLocalLive, kLocalNext}) {
        Car(own, "vp_frd_cobra_04", 1);
        CHECK(Take(own));
        CHECK(g_base[own + kRoofByte] == 0);
        CHECK(!Take(own));
    }

    // Another player's car keeps the roof.
    Car(kOtherLive, "vp_frd_cobra_04", 1);
    CHECK(!Take(kOtherLive));
    CHECK(g_base[kOtherLive + kRoofByte] == 1);

    // The other two, as the configs spell them.
    Car(kSlot0, "vp_lam_murcielago_06", 1);
    CHECK(Take(kSlot0));
    Car(kSlot0, "vp_lam_murcielago_06_DUB", 1);
    CHECK(Take(kSlot0));

    // Cars that are not among the three keep their byte.
    for (const char* model : {"vp_pon_solstice_06", "vp_nsn_350z_06", "vp_lam_murcielago_06_x", "vp_frd_cobra_0", ""}) {
        Car(kSlot0, model, 1);
        CHECK(!Take(kSlot0));
        CHECK(g_base[kSlot0 + kRoofByte] == 1);
    }

    // Nothing but the roof byte changes.
    Car(kSlot0, "vp_frd_cobra_04", 1);
    g_base[kSlot0 + kRoofByte - 1] = 3;
    g_base[kSlot0 + kRoofByte + 1] = 4;
    CHECK(Take(kSlot0));
    CHECK(g_base[kSlot0 + kRoofByte - 1] == 3 && g_base[kSlot0 + kRoofByte + 1] == 4);

    // No loader table yet: only the garage is known to be the player's.
    Write32(kCarManager, 0);
    Car(kLocalLive, "vp_frd_cobra_04", 1);
    CHECK(!Take(kLocalLive));
    Car(kSlot1, "vp_frd_cobra_04", 1);
    CHECK(Take(kSlot1));
    CHECK(!Take(0));

    std::printf("%s: %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
