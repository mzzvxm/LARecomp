#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace mcla::gpu {

// The source, record and shadow are separate buffers. Each index selects a
// 64-byte source block; record blocks are packed in index order.
inline void CopyChangedConstantBlocks(const uint8_t* bank, uint8_t* shadow,
                                      const uint8_t* indices, size_t count, uint8_t* record) {
  for (size_t k = 0; k < count; ++k) {
    const size_t at = size_t(indices[k]) * 64;
    const uint8_t* src = bank + at;
    uint8_t* dst = record + k * 64;
    uint8_t* saved = shadow + at;
#if defined(_M_X64) || defined(__x86_64__)
    const __m128i a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src));
    const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 16));
    const __m128i c = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 32));
    const __m128i d = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 48));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), a);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 16), b);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 32), c);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 48), d);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(saved), a);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(saved + 16), b);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(saved + 32), c);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(saved + 48), d);
#else
    std::memcpy(dst, src, 64);
    std::memcpy(saved, src, 64);
#endif
  }
}

}  // namespace mcla::gpu
