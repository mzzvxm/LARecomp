#pragma once
// ===========================================================================
// A car model's pack must not release a texture that is not one (car_pack_guard.cpp).
// Pure: no guest, no SDK; car_pack_guard_test.cpp checks it.
// ===========================================================================
// sub_823242D0 destroys the resource the game unloads with a car model. It holds up to three textures, at +20, +24 and +28, and gives each one back:
// it takes one off the count at texture+8 and, at zero, calls the destructor in the texture's vtable. A crash report showed 0xFFFFFFFE in one of
// them as a session was left, so the count was taken from guest address 6. What wrote it is not known.
// A member that is not a texture is cleared before the game reads it. What it pointed to, if anything, is left alone.
// ===========================================================================

#include <cstdint>

namespace mcla::hooks::car_pack {

inline constexpr uint32_t kTextures[] = {20, 24, 28};

// Whether `member` can be released. `Mem` answers Usable(address, bytes) (mapped, readable and writable) and Read(address) (a big-endian u32).
template <typename Mem>
bool IsReleasable(const Mem& mem, uint32_t member) {
    // The first 64 KB are never mapped, an object is word aligned, and the game's vtables are in its image.
    if (member < 0x10000u || (member & 3u) != 0 || !mem.Usable(member, 12)) return false;
    const uint32_t vtable = mem.Read(member);
    return vtable >= 0x82000000u && vtable < 0x83000000u;
}

// Clears the members of the pack at `pack` that cannot be released. `bad(offset, value)` is told of each. Returns how many.
template <typename Mem, typename Bad>
int ClearBadTextures(Mem& mem, uint32_t pack, Bad bad) {
    int cleared = 0;
    for (const uint32_t offset : kTextures) {
        const uint32_t member = mem.Read(pack + offset);
        if (member == 0 || IsReleasable(mem, member)) continue;
        bad(offset, member);
        mem.Write(pack + offset, 0);
        ++cleared;
    }
    return cleared;
}

}  // namespace mcla::hooks::car_pack
