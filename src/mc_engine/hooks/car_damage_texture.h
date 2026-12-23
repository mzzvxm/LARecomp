#pragma once
// A car's damage object keeps a pointer to a texture inside the car type's
// streamed resource. When one car of a type is retired and another is set up
// right after it, the second takes the pointer while the release of the old
// resource is still on its way, and the streaming thread then destroys the
// texture under it. The registry knows which damage objects hold which texture,
// so the pointer can be cleared when the texture goes, and renewed from the
// type's current resource before each draw. The game draws its default texture
// while the pointer is zero.
//
// Memory is the guest's memory: Read(address) and Write(address, value) of
// big-endian words, and Readable(address), whether a word can be read there.

#include <cstdint>
#include <map>
#include <mutex>
#include <set>

namespace mc::car_damage {

inline constexpr uint32_t kObjectVtable = 0x82042E44u;   // mcVertDamageTexture
inline constexpr uint32_t kTextureVtable = 0x8200A45Cu;  // rage::grcTextureXenon
inline constexpr uint32_t kObjectTexture = 2032;         // damage object -> texture

// The texture the car type would hand out now, or 0. This is the game's own
// rule (823718F8): the type must be loaded, and of its two streamed versions
// the first that is resident wins.
template <typename Memory> uint32_t TypeTexture(Memory& mem, uint32_t car, uint32_t object) {
    if (!car || mem.Read(car + 1020) != object) return 0;
    const uint32_t config = mem.Read(car + 20);
    const uint32_t gfx_type = config ? mem.Read(config + 80) : 0;
    const uint32_t record = gfx_type ? mem.Read(gfx_type + 32) : 0;
    if (!record || mem.Read(record + 6636) != 3) return 0;
    for (uint32_t offset : {6612u, 6616u}) {
        const uint32_t handle = mem.Read(record + offset);
        if (handle && (mem.Read(handle + 8) & 0x30000000u) == 0x30000000u) {
            const uint32_t resource = mem.Read(handle);
            return resource && mem.Readable(resource + 24) ? mem.Read(resource + 24) : 0;
        }
    }
    return 0;
}

// Not thread safe by itself: Guard() covers every call below.
class Registry {
public:
    std::unique_lock<std::mutex> Guard() { return std::unique_lock<std::mutex>(mutex_); }

    // The damage object has just been given its texture.
    template <typename Memory> void Add(Memory& mem, uint32_t object) { Set(mem, object, mem.Read(object + kObjectTexture)); }

    void Remove(uint32_t object) { held_.erase(object); }

    // Before a draw. `current` is TypeTexture(), and `known` says whether the
    // car was known to ask it; without a car the object keeps what it has.
    template <typename Memory> void Renew(Memory& mem, uint32_t object, uint32_t current, bool known) {
        Set(mem, object, known ? current : mem.Read(object + kObjectTexture));
    }

    // The texture's destructor is about to run. True when a damage object holds
    // it: the caller then waits out any draw and calls Clear().
    bool Dying(uint32_t texture) {
        dead_.insert(texture);
        for (const auto& [object, held] : held_) {
            if (held == texture) return true;
        }
        return false;
    }

    // Returns how many objects were cleared.
    template <typename Memory> int Clear(Memory& mem, uint32_t texture) {
        int cleared = 0;
        for (auto it = held_.begin(); it != held_.end();) {
            if (it->second != texture) {
                ++it;
                continue;
            }
            const uint32_t object = it->first;
            // The object may have been freed without its destructor: leave that
            // memory alone.
            if (mem.Read(object) == kObjectVtable && mem.Read(object + kObjectTexture) == texture) {
                mem.Write(object + kObjectTexture, 0);
                it->second = 0;
                ++cleared;
                ++it;
            } else {
                it = held_.erase(it);
            }
        }
        return cleared;
    }

    // A texture has been built at this address: the address is good again.
    void Constructed(uint32_t texture) { dead_.erase(texture); }

private:
    // A pointer is kept only while it names a live texture.
    template <typename Memory> void Set(Memory& mem, uint32_t object, uint32_t texture) {
        if (texture && (dead_.count(texture) || !mem.Readable(texture) || mem.Read(texture) != kTextureVtable)) {
            texture = 0;
        }
        if (mem.Read(object + kObjectTexture) != texture) mem.Write(object + kObjectTexture, texture);
        held_[object] = texture;
    }

    std::mutex mutex_;
    std::map<uint32_t, uint32_t> held_;  // damage object -> the texture it holds
    std::set<uint32_t> dead_;            // destroyed, and nothing built there since
};

}  // namespace mc::car_damage
