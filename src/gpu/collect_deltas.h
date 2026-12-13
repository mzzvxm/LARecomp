#pragma once

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include "guest_device.h"
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif

namespace mcla::gpu {

// memcmp(a, b, kConstantBlockBytes) == 0 without a call into vcruntime140: the
// compiler does not expand it, and a draw compares a few blocks (0.03 ms a frame in the
// profile, mostly the call).
inline bool SameBlock(const uint8_t* a, const uint8_t* b) {
  static_assert(guest::kConstantBlockBytes == 64, "four 16-byte compares");
#if defined(_M_X64) || defined(__x86_64__)
  const auto load = [](const uint8_t* p, int k) {
    return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p) + k);
  };
  const __m128i e0 = _mm_cmpeq_epi8(load(a, 0), load(b, 0));
  const __m128i e1 = _mm_cmpeq_epi8(load(a, 1), load(b, 1));
  const __m128i e2 = _mm_cmpeq_epi8(load(a, 2), load(b, 2));
  const __m128i e3 = _mm_cmpeq_epi8(load(a, 3), load(b, 3));
  return _mm_movemask_epi8(_mm_and_si128(_mm_and_si128(e0, e1), _mm_and_si128(e2, e3))) == 0xFFFF;
#else
  return std::memcmp(a, b, guest::kConstantBlockBytes) == 0;
#endif
}

// The deltas of one bank: blocks whose bytes differ from the shadow, among the
// ones the dirty mask names -- or among all of them when verifying. A block
// whose bit is set but whose bytes did not change is not sent.
inline void CollectDeltas(const uint8_t* bank, const uint8_t* shadow, bool shadow_valid, uint64_t dirty,
                   bool verify, std::array<uint8_t, guest::kConstantBlocksPerBank>& out,
                   uint32_t& count, uint32_t& masked, uint32_t& unmasked) {
  count = 0;
  if (shadow_valid && !verify) {
    // Only a block the mask names can be sent, so visit those alone, lowest
    // block first (bit 63 is block 0) as the full walk below does, instead of
    // testing all 64 bits of both banks at every draw.
    static_assert(guest::kConstantBlocksPerBank == 64, "one mask bit per block");
    for (uint64_t bits = dirty; bits != 0;) {
      const uint32_t i = uint32_t(std::countl_zero(bits));
      bits &= ~(uint64_t(1) << (63 - i));
      const uint32_t at = i * guest::kConstantBlockBytes;
      if (SameBlock(bank + at, shadow + at)) {
        continue;
      }
      out[count++] = uint8_t(i);
      ++masked;
    }
    return;
  }
  for (uint32_t i = 0; i < guest::kConstantBlocksPerBank; ++i) {
    const bool named = ((dirty >> (63 - i)) & 1u) != 0;
    if (shadow_valid && !named && !verify) {
      continue;
    }
    const uint32_t at = i * guest::kConstantBlockBytes;
    if (shadow_valid && SameBlock(bank + at, shadow + at)) {
      continue;
    }
    out[count++] = uint8_t(i);
    if (!shadow_valid || named) {
      ++masked;
    } else {
      ++unmasked;
    }
  }
}


}  // namespace mcla::gpu
