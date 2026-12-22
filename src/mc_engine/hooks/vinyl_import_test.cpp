#include <string>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <toml++/toml.hpp>

union PPCRegister {
    uint64_t u64;
    uint32_t u32;
    uint8_t u8;
};

static std::array<uint8_t, 8192> memory;
static unsigned reads, fail_at;
namespace larecomp::guest {
uint8_t* Membase() { return memory.data(); }
}

static bool ReadExtraLayer(uint32_t block, uint32_t stream, uint32_t scratch) {
    if (block != 64 || stream != 123 || scratch != 64 + 2244 + 287 * 20) return false;
    std::memset(memory.data() + scratch, 0xaa, 20);
    return ++reads != fail_at;
}

#include "vinyl_import.inc"

int main(int argc, char** argv) {
    // Dispatch the production hook with the register mapping used by codegen.
    const auto root = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
    const auto config = toml::parse_file(argc > 1 ? argv[1] : (root / "larecomp_config.toml").string());
    auto* hooks = config["midasm_hook"].as_array();
    if (!hooks) return 1;
    for (const auto& node : *hooks) {
        if (!node.is_table()) continue;
        const auto& hook = *node.as_table();
        if (hook["address"].value_or(0u) != 0x82395DA8u ||
            hook["name"].value_or(std::string{}) != "Hook_FinishVinylSurface") continue;
        const auto* regs = hook["registers"].as_array();
        if (!regs || regs->size() != 6) return 1;
        std::array<unsigned, 6> ids{};
        for (unsigned i = 0; i < ids.size(); ++i) {
            const auto name = (*regs)[i].value_or(std::string{});
            if (name.size() != 3 || name[0] != 'r') return 1;
            ids[i] = std::stoul(name.substr(1));
            if (ids[i] >= 32) return 1;
        }
        auto run = [&](unsigned surface, unsigned cap, unsigned count, unsigned fail, bool ok) {
            PPCRegister r[32]{};
            r[25].u64 = count;
            r[27].u64 = 123;
            r[28].u64 = surface * 4;
            r[29].u64 = ok;
            r[30].u64 = 64;
            r[31].u64 = cap;
            reads = g_droppedBumperLayers = 0;
            fail_at = fail;
            memory.fill(0x55);
            const auto before = memory;
            Hook_FinishVinylSurface(r[ids[0]], r[ids[1]], r[ids[2]], r[ids[3]], r[ids[4]], r[ids[5]]);
            const unsigned extra = ok && surface >= 3 && count > cap ? count - cap : 0;
            return memory == before && reads == (fail ? fail : extra) &&
                   g_droppedBumperLayers == (fail ? fail - 1 : extra) && r[29].u64 == (ok && !fail);
        };
        for (unsigned surface = 0; surface < 5; ++surface) {
            for (unsigned cap : {16u, 31u}) {
                for (unsigned count = 0; count <= 31; ++count) {
                    if (!run(surface, surface < 3 ? 64 : cap, count, 0, true)) return 1;
                }
            }
        }
        if (!run(3, 16, 31, 3, true) || !run(4, 16, 31, 0, false)) return 1;
        std::puts("PASS: registered bumper hook, both limits, scratch restored, read errors propagated");
        return 0;
    }
    std::puts("Missing bumper import hook");
    return 1;
}
