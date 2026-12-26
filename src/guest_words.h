#pragma once
//
// Big-endian words in guest memory, loaded and stored in one access each.
//
// The game's threads change guest words while we read them, and they read words that we write. A word put together
// byte by byte can be half one value and half another (issue 148: a crash on a pointer read that way), because the
// compiler is free to load the bytes at different times. An aligned word here is one volatile access, as the
// recompiled game's own loads and stores are. An unaligned one is a fixed-size copy: the same result, with no promise
// about other threads.
//

#include <bit>
#include <cstdint>
#include <cstring>
#if defined(_MSC_VER) && !defined(__clang__)
#include <stdlib.h>
#endif

namespace larecomp::be {

static_assert(std::endian::native == std::endian::little);

inline uint16_t Swap(uint16_t v) {
#if defined(_MSC_VER) && !defined(__clang__)
    return _byteswap_ushort(v);
#else
    return __builtin_bswap16(v);
#endif
}
inline uint32_t Swap(uint32_t v) {
#if defined(_MSC_VER) && !defined(__clang__)
    return _byteswap_ulong(v);
#else
    return __builtin_bswap32(v);
#endif
}
inline uint64_t Swap(uint64_t v) {
#if defined(_MSC_VER) && !defined(__clang__)
    return _byteswap_uint64(v);
#else
    return __builtin_bswap64(v);
#endif
}

template <class T>
inline T Load(const uint8_t* p) {
    if ((reinterpret_cast<uintptr_t>(p) & (sizeof(T) - 1)) == 0) return Swap(*reinterpret_cast<const volatile T*>(p));
    T v;
    std::memcpy(&v, p, sizeof(T));
    return Swap(v);
}

template <class T>
inline void Store(uint8_t* p, T value) {
    const T v = Swap(value);
    if ((reinterpret_cast<uintptr_t>(p) & (sizeof(T) - 1)) == 0) {
        *reinterpret_cast<volatile T*>(p) = v;
        return;
    }
    std::memcpy(p, &v, sizeof(T));
}

inline uint16_t Load16(const uint8_t* p) { return Load<uint16_t>(p); }
inline uint32_t Load32(const uint8_t* p) { return Load<uint32_t>(p); }
inline uint64_t Load64(const uint8_t* p) { return Load<uint64_t>(p); }
inline float LoadF32(const uint8_t* p) { return std::bit_cast<float>(Load32(p)); }
inline double LoadF64(const uint8_t* p) { return std::bit_cast<double>(Load64(p)); }

inline void Store16(uint8_t* p, uint16_t v) { Store<uint16_t>(p, v); }
inline void Store32(uint8_t* p, uint32_t v) { Store<uint32_t>(p, v); }
inline void Store64(uint8_t* p, uint64_t v) { Store<uint64_t>(p, v); }
inline void StoreF32(uint8_t* p, float v) { Store32(p, std::bit_cast<uint32_t>(v)); }
inline void StoreF64(uint8_t* p, double v) { Store64(p, std::bit_cast<uint64_t>(v)); }

}  // namespace larecomp::be
