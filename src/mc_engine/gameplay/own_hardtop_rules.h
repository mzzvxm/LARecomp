#pragma once
//
// Which hardtops own_hardtop.cpp takes off. Plain rules over guest memory, so the
// host test runs them without the game.
//
// vp_frd_cobra_04, vp_lam_murcielago_06 and vp_lam_murcielago_06_DUB have one top
// part, conv_topup variant 1: a roof. No shop sells it and none of the game's car
// configs has it. The car loader (sub_822AAA18) puts it on another player's car
// that it builds without an interior, in a session of more than 8. On the
// player's own car it is a fault: it cannot be taken off, and it is saved.
//

#include <cstdint>
#include <string_view>

namespace larecomp::own_hardtop {

inline constexpr uint32_t kConfigSize = 8176;
inline constexpr uint32_t kRoofByte = 0x861;      // CarConfig: the variant of part slot 1, conv_topup
inline constexpr uint32_t kModelName = 8109;      // CarConfig: the car's model, 32 bytes
inline constexpr uint32_t kCarManager = 0x82874374;  // pointer to the table of car loaders
inline constexpr uint32_t kLocalLoaders[] = {2, 34};  // the local player's entry in each of its two halves
inline constexpr uint32_t kLoaderConfig = 52;
inline constexpr uint32_t kLoaderNextConfig = 60;
inline constexpr uint32_t kLoaderPlayer = 904;    // 0 = the local player

inline constexpr std::string_view kModels[] = {"vp_frd_cobra_04", "vp_lam_murcielago_06", "vp_lam_murcielago_06_dub"};

inline bool HasForcedRoofOnly(std::string_view name) {
    for (const std::string_view model : kModels) {
        if (name.size() != model.size()) continue;
        size_t i = 0;
        for (; i < name.size(); ++i) {
            const char c = name[i] >= 'A' && name[i] <= 'Z' ? char(name[i] - 'A' + 'a') : name[i];
            if (c != model[i]) break;
        }
        if (i == name.size()) return true;
    }
    return false;
}

inline uint32_t Read32(const uint8_t* base, uint32_t at) {
    return (uint32_t(base[at]) << 24) | (uint32_t(base[at + 1]) << 16) | (uint32_t(base[at + 2]) << 8) | base[at + 3];
}

inline std::string_view ModelOf(const uint8_t* base, uint32_t config) {
    const char* name = reinterpret_cast<const char*>(base + config + kModelName);
    size_t length = 0;
    while (length < 32 && name[length]) ++length;
    return {name, length};
}

// A config of the player's own: a garage slot, or what the local player's car
// loader holds. `slot_address(i)` is the config of garage slot i.
template <typename SlotAddress>
bool IsPlayersOwn(const uint8_t* base, uint32_t config, uint32_t slots, SlotAddress&& slot_address) {
    for (uint32_t i = 0; i < slots; ++i)
        if (slot_address(i) == config) return true;
    const uint32_t manager = Read32(base, kCarManager);
    if (!manager) return false;
    for (const uint32_t entry : kLocalLoaders) {
        const uint32_t loader = Read32(base, manager + 4 * entry);
        if (!loader || Read32(base, loader + kLoaderPlayer) != 0) continue;
        if (Read32(base, loader + kLoaderConfig) == config || Read32(base, loader + kLoaderNextConfig) == config) return true;
    }
    return false;
}

// Takes the roof off `config` if it is the player's own and one of the three.
// True when it did.
template <typename SlotAddress>
bool Remove(uint8_t* base, uint32_t config, uint32_t slots, SlotAddress&& slot_address) {
    if (!config || !base[config + kRoofByte] || !HasForcedRoofOnly(ModelOf(base, config))) return false;
    if (!IsPlayersOwn(base, config, slots, slot_address)) return false;
    base[config + kRoofByte] = 0;
    return true;
}

}  // namespace larecomp::own_hardtop
