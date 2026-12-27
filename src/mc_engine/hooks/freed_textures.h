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

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <unordered_map>
#include <vector>

namespace mc::freed_textures {

// The immediate mode's own copy of the texture it bound last.
inline constexpr uint32_t kCurrentTexture = 0x82839710u;

// Whether a page with this protection and allocation state can be read and
// written. A decommitted page keeps its protection, so the protection alone
// says yes where the access faults (memory the host has given back).
constexpr bool PageUsable(uint32_t protect, uint32_t state, uint32_t read_write, uint32_t committed) {
    return (state & committed) != 0 && (protect & read_write) == read_write;
}

// The slot sub_82189CE0 stores into, or 0 when it stores nothing. `block` is
// its parameter block, whose first word is the array, and `index` counts from 1.
template <typename Memory> uint32_t Slot(Memory& mem, uint32_t block, uint32_t index) {
    return index ? mem.Read(block) + (index - 1) * 4 : 0;
}

// Whether the texture a slot holds can still be released. A release takes one off
// the word at texture+8, so a slot left pointing at memory since given to
// something else would change a word of that. A texture, like every object the
// game releases through a vtable, starts with an address in the game's image.
template <typename Memory> bool Releasable(Memory& mem, uint32_t texture) {
    if (!mem.Writable(texture) || !mem.Writable(texture + 8)) return false;
    const uint32_t vtable = mem.Read(texture);
    return vtable >= 0x82000000u && vtable < 0x83000000u;
}

// Not thread safe by itself. It holds what the slots hold now, one entry a slot:
// a slot bound again gives up its old texture, so a long drive adds only slots
// it has not seen. Their memory is freed without a word, so each new slot also
// looks at a few old entries and drops those whose slot no longer holds its
// texture: the entries stay within a small multiple of the slots that do.
class Registry {
public:
    // Old entries looked at for each new one, and the most buckets passed over
    // to find them.
    static constexpr size_t kLookedAt = 4, kBuckets = 32;

    // `slot` is about to be given `texture`, or emptied when it is 0. Every
    // earlier call's store has to be done: old entries are read back here.
    template <typename Memory> void Bound(Memory& mem, uint32_t slot, uint32_t texture) {
        if (texture && !slots_.count(slot)) DropStale(mem);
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
    // Looks at the next few entries. One is dropped only when its slot cannot
    // be written (Dying would leave it alone too) or holds something else.
    template <typename Memory> void DropStale(Memory& mem) {
        uint32_t stale[kLookedAt * 2];
        size_t dropped = 0, looked = 0;
        const size_t buckets = slots_.bucket_count();
        for (size_t n = 0; n < kBuckets && n < buckets && looked < kLookedAt; ++n) {
            cursor_ = (cursor_ + 1) % buckets;
            for (auto it = slots_.begin(cursor_); it != slots_.end(cursor_); ++it, ++looked) {
                if (dropped < std::size(stale) &&
                    (!mem.Writable(it->first) || mem.Read(it->first) != it->second.texture))
                    stale[dropped++] = it->first;
            }
        }
        for (size_t i = 0; i < dropped; ++i) {
            const auto it = slots_.find(stale[i]);
            Forget(it->second);
            slots_.erase(it);
        }
    }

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
        if (holders.empty()) textures_.erase(held.texture);
    }

    std::unordered_map<uint32_t, Held> slots_;                      // slot -> what it was last given
    std::unordered_map<uint32_t, std::vector<uint32_t>> textures_;  // texture -> the slots given it
    size_t cursor_ = 0;  // the bucket of slots_ looked at last
};

}  // namespace mc::freed_textures
