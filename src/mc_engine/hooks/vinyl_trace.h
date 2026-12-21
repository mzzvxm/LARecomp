#pragma once
// Shared diagnostic state for vinyl_trace: the vinyl texture keys the game
// composites into, so the GPU side (resolve.cpp, resolve_memory.cpp,
// textures.cpp) can log only the resolves, encodes, locks and binds that belong
// to a car's livery. Off unless the hidden vinyl_trace setting is on.

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace larecomp::vinyl_trace {

struct Key {
    uint32_t base_page = 0;
    uint32_t mip_page = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    uint8_t format = 0;
    uint8_t mip_max_level = 0;
    uint8_t dimension = 0;
    uint8_t tiled = 0;
    uint8_t endian = 0;
    uint8_t packed_mips = 0;

    bool valid() const { return width != 0 && height != 0; }
    bool operator==(const Key& o) const {
        return base_page == o.base_page && mip_page == o.mip_page && width == o.width &&
               height == o.height && format == o.format && mip_max_level == o.mip_max_level &&
               dimension == o.dimension && tiled == o.tiled && endian == o.endian &&
               packed_mips == o.packed_mips;
    }
};

inline std::atomic<bool> g_enabled{false};
inline std::atomic<uint32_t> g_guest_frame{0};
inline std::atomic<uint32_t> g_forced_regen_wa{0};
inline std::atomic<uint32_t> g_forced_regen_paint{0};
inline std::atomic<bool> g_forced_regen_reset_done{false};
inline std::mutex g_mu;
inline std::array<Key, 128> g_keys{};
inline size_t g_key_count = 0;

inline uint64_t NowMs() {
    static const auto start = std::chrono::steady_clock::now();
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - start)
                        .count());
}

inline void SetEnabled(bool on) {
    g_enabled.store(on, std::memory_order_relaxed);
}

inline bool Enabled() {
    return g_enabled.load(std::memory_order_relaxed);
}

inline void Register(const Key& key) {
    if (!Enabled() || !key.valid()) return;
    std::lock_guard lock(g_mu);
    for (size_t i = 0; i < g_key_count; ++i) {
        if (g_keys[i] == key) return;
    }
    if (g_key_count == g_keys.size()) {
        for (size_t i = 1; i < g_keys.size(); ++i) g_keys[i - 1] = g_keys[i];
        g_key_count = g_keys.size() - 1;
    }
    g_keys[g_key_count++] = key;
}

inline bool Matches(uint32_t base_page, uint32_t mip_page, uint16_t width, uint16_t height,
                    uint8_t format, uint8_t mip_max_level) {
    if (!Enabled()) return false;
    std::lock_guard lock(g_mu);
    for (size_t i = 0; i < g_key_count; ++i) {
        const Key& k = g_keys[i];
        if (k.base_page == base_page && k.width == width && k.height == height &&
            k.format == format && k.mip_max_level == mip_max_level) {
            return true;
        }
        if (base_page == 0 && mip_page != 0 && k.mip_page == mip_page && k.width == width &&
            k.height == height && k.format == format && k.mip_max_level == mip_max_level) {
            return true;
        }
    }
    return false;
}

inline bool TraceFetch(const Key& key, uint32_t frame, uint64_t ps_identity) {
    struct Entry {
        uint32_t base_page = 0;
        uint16_t width = 0, height = 0;
        uint8_t format = 0;
        uint64_t ps = 0;
        uint32_t frame = 0;
    };
    static std::mutex mu;
    static std::array<Entry, 128> entries{};
    static size_t count = 0;
    std::lock_guard lock(mu);
    for (size_t i = 0; i < count; ++i) {
        Entry& e = entries[i];
        if (e.base_page == key.base_page && e.width == key.width &&
            e.height == key.height && e.format == key.format && e.ps == ps_identity) {
            if (frame < e.frame + 60) return false;
            e.frame = frame;
            return true;
        }
    }
    if (count < entries.size()) {
        entries[count++] = Entry{key.base_page, key.width, key.height, key.format, ps_identity,
                                 frame};
        return true;
    }
    return false;
}

// Decodes a D3DTexture resource or wrapper from guest memory into a key.
// Defined in vinyl.cpp, where the guest memory helpers live.
bool ParseResourceKey(uint32_t obj, Key& out);

}  // namespace larecomp::vinyl_trace
