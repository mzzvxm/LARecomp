#pragma once
// ===========================================================================
// A streamed model is destroyed only through children that are still objects (drawable_guard.cpp).
// Pure: no guest, no SDK; drawable_guard_test.cpp checks it.
// ===========================================================================
// sub_82324D40 destroys a drawable (a car part, a wheel, any streamed model) when the streamer gives it back: its
// three levels of detail, their models, each model's geometries and each geometry's vertex and index buffers. A crash
// report showed one of the words on that walk holding 0x00D28201, so the game took a destructor's address from there.
// What wrote over the model is not known.
// A child that is no longer what the destructor takes it for is cleared first, and the destructor passes it by. The
// child lies in the block that is being given back, so nothing else has to release it. What was found is reported
// with the words around it, which is what can tell who wrote there.
// ===========================================================================

#include <cstdint>

namespace mcla::hooks::drawable_guard {

inline constexpr uint32_t kBufferCount = 0x827D6488u;  // how many vertex and index buffers a geometry holds
inline constexpr uint32_t kMaxEntries = 4096;          // no model array comes near this

// `Mem` answers Usable(address, bytes) (mapped, readable and writable), Read(address) (a big-endian u32) and takes
// Write(address, u32). `Bad` is told (what, holder, offset, value) of every word that is cleared.
template <typename Mem, typename Bad>
struct Walk {
    Mem& mem;
    Bad& bad;
    int cleared = 0;

    uint32_t Count(uint32_t address) const { return mem.Read(address) >> 16; }  // the u16 at an aligned address

    // Something the destructor hands back by its address.
    bool IsBlock(uint32_t at) const { return at >= 0x10000u && mem.Usable(at, 4); }

    // Something the destructor calls through: a word-aligned object whose vtable is in the game's image.
    bool IsObject(uint32_t at, uint32_t bytes) const {
        if (at < 0x10000u || (at & 3u) != 0 || !mem.Usable(at, bytes)) return false;
        const uint32_t vtable = mem.Read(at);
        return vtable >= 0x82000000u && vtable < 0x83000000u;
    }

    void Clear(const char* what, uint32_t holder, uint32_t offset) {
        bad(what, holder, offset, mem.Read(holder + offset));
        mem.Write(holder + offset, 0);
        ++cleared;
    }

    void Block(const char* what, uint32_t holder, uint32_t offset) {
        const uint32_t at = mem.Read(holder + offset);
        if (at != 0 && !IsBlock(at)) Clear(what, holder, offset);
    }

    // The object at holder+offset, or 0 when there is none to walk into.
    uint32_t Object(const char* what, uint32_t holder, uint32_t offset, uint32_t bytes) {
        const uint32_t at = mem.Read(holder + offset);
        if (at == 0) return 0;
        if (IsObject(at, bytes)) return at;
        Clear(what, holder, offset);
        return 0;
    }

    // The entries of a pointer array whose address is at holder+0 and whose u16 count is at holder+4. A broken array
    // is reported and left empty, its address and both counts cleared, so the destructor neither reads nor frees it.
    uint32_t Array(const char* what, uint32_t holder, uint32_t& count) {
        const uint32_t at = mem.Read(holder);
        count = Count(holder + 4);
        if (count == 0) return at;
        if (count <= kMaxEntries && (at & 3u) == 0 && at >= 0x10000u && mem.Usable(at, 4 * count)) return at;
        Clear(what, holder, 0);
        mem.Write(holder + 4, 0);
        count = 0;
        return 0;
    }

    void Geometry(uint32_t geometry) {
        uint32_t buffers = mem.Read(kBufferCount);
        if (buffers > 4) buffers = 4;
        for (uint32_t i = 0; i < buffers; ++i) {
            Object("a vertex buffer", geometry, 12 + 4 * i, 4);
            Object("an index buffer", geometry, 28 + 4 * i, 4);
        }
        Block("a geometry's block", geometry, 56);
    }

    void Model(uint32_t model) {
        Block("a model's block", model, 12);
        Block("a model's block", model, 16);
        uint32_t count = 0;
        const uint32_t array = Array("a geometry list", model + 4, count);
        for (uint32_t i = 0; i < count; ++i)
            if (const uint32_t geometry = Object("a geometry", array, 4 * i, 68)) Geometry(geometry);
    }

    void Drawable(uint32_t drawable) {
        Object("a drawable's object", drawable, 44, 4);
        for (uint32_t level = 0; level < 3; ++level) {
            const uint32_t lod = mem.Read(drawable + 8 + 4 * level);
            if (lod == 0) continue;
            if ((lod & 3u) != 0 || lod < 0x10000u || !mem.Usable(lod, 16)) {
                Clear("a level of detail", drawable, 8 + 4 * level);
                continue;
            }
            uint32_t count = 0;
            const uint32_t array = Array("a model list", lod, count);
            for (uint32_t i = 0; i < count; ++i)
                if (const uint32_t model = Object("a model", array, 4 * i, 20)) Model(model);
        }
    }
};

// Clears what the destructor of the drawable at `drawable` could not survive. Returns how many words.
template <typename Mem, typename Bad>
int ClearBroken(Mem& mem, uint32_t drawable, Bad bad) {
    Walk<Mem, Bad> walk{mem, bad};
    walk.Drawable(drawable);
    return walk.cleared;
}

}  // namespace mcla::hooks::drawable_guard
