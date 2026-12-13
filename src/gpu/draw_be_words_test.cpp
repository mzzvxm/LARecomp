#include "draw_be_words.h"

#include <array>
#include <cstdint>
#include <cstdio>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

using namespace mcla::gpu;

int main() {
  std::array<uint8_t, 4 * 64 + 16> input{};
  for (size_t i = 0; i < input.size(); ++i) input[i] = uint8_t((i * 179 + 37) ^ (i >> 2));
  for (size_t offset = 0; offset < 16; ++offset) {
    for (size_t count = 0; count <= 64; ++count) {
      std::array<uint32_t, 66> actual, expected;
      actual.fill(0xa5a5a5a5u);
      expected = actual;
      for (size_t i = 0; i < count; ++i) {
        const uint8_t* p = input.data() + offset + 4 * i;
        expected[i + 1] = uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 |
                          uint32_t(p[2]) << 8 | uint32_t(p[3]);
      }
      CopyDrawBeWords(actual.data() + 1, input.data() + offset, count);
      if (actual != expected) {
        std::fprintf(stderr, "wrong words at offset %zu, count %zu\n", offset, count);
        return 1;
      }
    }
  }
#if defined(_WIN32)
  SYSTEM_INFO info;
  GetSystemInfo(&info);
  const size_t page = info.dwPageSize;
  auto* memory = static_cast<uint8_t*>(VirtualAlloc(nullptr, page * 2, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  DWORD old;
  if (!memory || !VirtualProtect(memory + page, page, PAGE_NOACCESS, &old)) return 1;
#else
  const size_t page = size_t(sysconf(_SC_PAGESIZE));
  auto* memory = static_cast<uint8_t*>(mmap(nullptr, page * 2, PROT_READ | PROT_WRITE,
                                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  if (memory == MAP_FAILED || mprotect(memory + page, page, PROT_NONE)) return 1;
#endif
  for (size_t count = 0; count <= 64; ++count) {
    uint8_t* input_end = memory + page - 4 * count;
    for (size_t i = 0; i < 4 * count; ++i) input_end[i] = uint8_t(i * 37);
#if defined(MCLA_TEST_BAD_OVERREAD)
    if (count == 1) {
      volatile uint8_t byte = input_end[4 * count];
      (void)byte;
    }
#endif
    std::array<uint32_t, 64> out{};
    CopyDrawBeWords(out.data(), input_end, count);
    for (size_t i = 0; i < count; ++i) {
      const uint8_t* p = input_end + 4 * i;
      const uint32_t expected = uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 |
                                uint32_t(p[2]) << 8 | p[3];
      if (out[i] != expected) return 1;
    }
  }
#if defined(_WIN32)
  VirtualFree(memory, 0, MEM_RELEASE);
#else
  munmap(memory, page * 2);
#endif
  return 0;
}
