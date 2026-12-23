#pragma once
// The game keeps counted pointers to textures in effect parameter slots: a car
// material's licence plate background, the immediate-mode slot and every other
// slot sub_82189CE0 (grcEffect::SetTexture) fills. A streamed resource's
// teardown destroys its textures whatever their count is, so the next bind
// releases, or the next draw reads, a texture that is gone. The registry
// remembers which slots were given each texture, and empties those that still
// hold it before it goes. An emptied slot is not released into, and the next
// bind stores into it as into any empty one.
//
// Memory is the guest's memory: Read(address) and Write(address, value) of
// big-endian words, and Writable(address), whether a word can be read and
// written there. A slot can be in memory that was freed since.

#include <cstdint>
#include <unordered_map>
#include <unordered_set>

namespace mc::freed_textures {

// The immediate mode's own copy of the texture it bound last.
inline constexpr uint32_t kCurrentTexture = 0x82839710u;

// The slot sub_82189CE0 stores into, or 0 when it stores nothing. `block` is
// its parameter block, whose first word is the array, and `index` counts from 1.
template <typename Memory> uint32_t Slot(Memory& mem, uint32_t block, uint32_t index) {
    return index ? mem.Read(block) + (index - 1) * 4 : 0;
}

// Not thread safe by itself.
class Registry {
public:
    void Bound(uint32_t slot, uint32_t texture) {
        if (texture) slots_[texture].insert(slot);
    }

    // The texture is about to be destroyed. Returns how many places were emptied.
    template <typename Memory> int Dying(Memory& mem, uint32_t texture) {
        int emptied = Empty(mem, kCurrentTexture, texture);
        const auto it = slots_.find(texture);
        if (it != slots_.end()) {
            for (const uint32_t slot : it->second)
                emptied += Empty(mem, slot, texture);
            slots_.erase(it);
        }
        return emptied;
    }

private:
    // Only a word that still holds the texture is written: a slot that was
    // rebound, or memory since used for something else, is left alone.
    template <typename Memory> static int Empty(Memory& mem, uint32_t address, uint32_t texture) {
        if (!texture || !mem.Writable(address) || mem.Read(address) != texture) return 0;
        mem.Write(address, 0);
        return 1;
    }

    std::unordered_map<uint32_t, std::unordered_set<uint32_t>> slots_;  // texture -> slots given it
};

}  // namespace mc::freed_textures
