#ifndef REXGLUE_HAS_XEO3_TARGET
// ===========================================================================
// The guard of a car model's name (car_model_name_guard.h).
// ===========================================================================

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <string>

#include <rex/ppc/context.h>
#include <rex/ppc/recompiled_code.h>

#include "larecomp_guest.h"
#include "mc_engine/core/logging.h"
#include "mc_engine/hooks/car_model_name_guard.h"
#include "settings/immortal.h"

REX_EXTERN(__imp__rex_sub_822E6C18);  // a model takes a copy of its name
REX_EXTERN(__imp__rex_sub_822E6BC0);  // a model's destructor

namespace {

namespace car_model = mcla::hooks::car_model;

constexpr int kReports = 8;

struct GuestMem {
    uint8_t* base;
    uint8_t Read8(uint32_t address) const { return base[address]; }
    uint32_t Read32(uint32_t address) const {
        uint32_t value;
        std::memcpy(&value, base + address, sizeof(value));
        return __builtin_bswap32(value);
    }
    void Write32(uint32_t address, uint32_t value) {
        value = __builtin_bswap32(value);
        std::memcpy(base + address, &value, sizeof(value));
    }
};

std::mutex g_mutex;
car_model::Names& g_names = larecomp::Leak<car_model::Names>();  // under g_mutex
int g_reports = 0;                                              // under g_mutex

void Report(const GuestMem& mem, const car_model::Damage& damage, const char* when) {
    if (g_reports >= kReports) return;
    ++g_reports;
    MC_ERROR("[car-model] the name pointer of the car model at {:08X} ('{}') was written over, seen {}: it holds {:08X} and was built "
             "with {:08X}; {}; please send this log to the developers",
             damage.model, damage.name, when, damage.found, damage.built_with,
             damage.put_back ? "put back" : "the old block no longer holds the name, so the model is left without one");
    // The model and what lies around it, inside its own page.
    const uint32_t page = damage.model & ~0xFFFu;
    const uint32_t from = damage.model - std::min(damage.model - page, 64u);
    const uint32_t to = std::min(damage.model + car_model::kBytes + 64u, page + 0x1000u);
    std::string words;
    for (uint32_t at = from; at + 4 <= to; at += 4) words += std::format(" {:08X}", mem.Read32(at));
    MC_ERROR("[car-model] from {:08X}:{}", from, words);
}

}  // namespace

extern "C" REX_FUNC(rex_sub_822E6C18) {
    const uint32_t model = ctx.r3.u32;
    __imp__rex_sub_822E6C18(ctx, base);
    const GuestMem mem{base};
    if (mem.Read32(model) != car_model::kVtable) return;
    const std::lock_guard lock(g_mutex);
    g_names.Built(mem, model);
}

extern "C" REX_FUNC(rex_sub_822E6BC0) {
    {
        GuestMem mem{base};
        const std::lock_guard lock(g_mutex);
        g_names.Destroying(mem, ctx.r3.u32, [&mem](const car_model::Damage& damage) { Report(mem, damage, "as the model is destroyed"); });
    }
    __imp__rex_sub_822E6BC0(ctx, base);
}

namespace mcla::hooks {

void TickCarModelNameGuard() {
    static uint32_t frames = 0;
    if (++frames % 60 != 0) return;
    uint8_t* base = larecomp::guest::Membase();
    if (!base) return;
    GuestMem mem{base};
    const std::lock_guard lock(g_mutex);
    g_names.CheckAll(mem, [&mem](const car_model::Damage& damage) { Report(mem, damage, "in play"); });
}

}  // namespace mcla::hooks
#else
namespace mcla::hooks {
void TickCarModelNameGuard() {}
}  // namespace mcla::hooks
#endif  // REXGLUE_HAS_XEO3_TARGET
