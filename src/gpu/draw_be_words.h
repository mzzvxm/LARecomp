#pragma once

#include <cstddef>
#include <cstdint>

#if (defined(_M_X64) || defined(__x86_64__)) && !defined(MCLA_DRAW_BE_FORCE_SCALAR)
#include <emmintrin.h>
#endif

namespace mcla::gpu {

// The input is a guest byte window and the output is a separate record.
inline void CopyDrawBeWords(uint32_t* out, const uint8_t* input, size_t count) {
  size_t i = 0;
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(MCLA_DRAW_BE_FORCE_SCALAR)
  for (; count - i >= 4; i += 4) {
    const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(input + 4 * i));
    const __m128i bytes = _mm_or_si128(_mm_srli_epi16(v, 8), _mm_slli_epi16(v, 8));
    const __m128i words = _mm_or_si128(_mm_srli_epi32(bytes, 16), _mm_slli_epi32(bytes, 16));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + i), words);
  }
#endif
  for (; i < count; ++i) {
    const uint8_t* p = input + 4 * i;
    out[i] = uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
  }
}

}  // namespace mcla::gpu
