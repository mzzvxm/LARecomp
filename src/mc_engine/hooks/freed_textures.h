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
#include <vector>

namespace mc::freed_textures {

// The immediate mode's own copy of the texture it bound last.
inline constexpr uint32_t kCurrentTexture = 0x82839710u;

// The slot sub_82189CE0 stores into, or 0 when it stores nothing. `block` is
// its parameter block, whose first word is the array, and `index` counts from 1.
template <typename Memory> uint32_t Slot(Memory& mem, uint32_t block, uint32_t index) {
    return index ? mem.Read(block) + (index - 1) * 4 : 0;
}

// Not thread safe by itself. It holds what the slots hold now, one entry a slot:
// a slot bound again gives up its old texture, so a long drive adds only slots
// it has not seen.
class Registry {
public:
    // `slot` is about to be given `texture`, or emptied when it is 0.
    void Bound(uint32_t slot, uint32_t texture) {
        auto it = slots_.find(slot);
        if (it != slots_.end()) {
            if (it->second.texture == texture) return;
            Forget(it->second);
        }
        if (!texture) {
            if (it != slots_.end()) slots_.erase(it);
            return;
        }
        if (it == slots_.end()) it = slots_.try_emplace(slot).first;
        std::vector<uint32_t>& holders = textures_[texture];
        it->second = {texture, static_cast<uint32_t>(holders.size())};
        holders.push_back(slot);
    }

    size_t Slots() const { return slots_.size(); }

    // The texture is about to be destroyed. Returns how many places were emptied.
    template <typename Memory> int Dying(Memory& mem, uint32_t texture) {
        int emptied = Empty(mem, kCurrentTexture, texture);
        const auto it = textures_.find(texture);
        if (it != textures_.end()) {
            for (const uint32_t slot : it->second) {
                emptied += Empty(mem, slot, texture);
                slots_.erase(slot);
            }
            textures_.erase(it);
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

    struct Held {
        uint32_t texture;
        uint32_t at;  // the slot's place in textures_[texture]
    };

    // Takes the slot out of its old texture's list; the last one moves into its place.
    void Forget(const Held& held) {
        std::vector<uint32_t>& holders = textures_.find(held.texture)->second;
        const uint32_t moved = holders.back();
        holders[held.at] = moved;
        holders.pop_back();
        if (held.at < holders.size()) slots_.find(moved)->second.at = held.at;
    }

    std::unordered_map<uint32_t, Held> slots_;                      // slot -> what it was last given
    std::unordered_map<uint32_t, std::vector<uint32_t>> textures_;  // texture -> the slots given it
};

}  // namespace mc::freed_textures
