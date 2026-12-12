#include "draw_constant_copy.h"
#include "records.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <vector>

using namespace mcla::gpu;
namespace {
constexpr uint32_t kBlocks = guest::kConstantBlocksPerBank;
constexpr uint32_t kBlockBytes = guest::kConstantBlockBytes;
using Bank = std::array<uint8_t, guest::kConstantBankBytes + 1>;

struct RecordedDraw {
  uint64_t vs_dirty;
  uint64_t ps_dirty;
  int32_t changed_vs;
  int32_t changed_ps;
  uint8_t value;
  uint32_t primitive;
};

// First draw has no shadow; then repeat unchanged state, name an unchanged block,
// change both banks and their endpoints, and use sparse and fully dirty masks.
constexpr RecordedDraw kDraws[] = {
    {~0ull, ~0ull, -1, -1, 0, 1}, {0, 0, -1, -1, 0, 2},
    {1ull << 63, 1ull << 63, -1, -1, 0, 3},
    {(1ull << 63) | 1, (1ull << 63) | 1, 0, 63, 17, 4},
    {1, 1ull << 63, 63, 0, 42, 5}, {~0ull, ~0ull, 31, 32, 93, 6},
    {0, 0, -1, -1, 0, 7}, {~0ull, ~0ull, 8, 8, 255, 8},
};

std::vector<uint8_t> Changed(const uint8_t* bank, const uint8_t* shadow,
                             bool valid, uint64_t dirty) {
  std::vector<uint8_t> result;
  for (uint32_t i = 0; i < kBlocks; ++i) {
    if (valid && !(dirty & (1ull << (63 - i)))) continue;
    if (!valid || std::memcmp(bank + i * kBlockBytes, shadow + i * kBlockBytes,
                              kBlockBytes) != 0) result.push_back(uint8_t(i));
  }
  return result;
}

// The old WriteDraw copies each 64-byte block separately to both destinations.
void OldCopy(const uint8_t* bank, uint8_t* shadow, const std::vector<uint8_t>& indices,
             uint8_t* out) {
  for (size_t k = 0; k < indices.size(); ++k) {
    const auto at = indices[k] * kBlockBytes;
    std::memcpy(out + k * kBlockBytes, bank + at, kBlockBytes);
    std::memcpy(shadow + at, bank + at, kBlockBytes);
  }
}

std::vector<uint8_t> Write(const RecordedDraw& draw, const Bank& vs, const Bank& ps,
                           Bank& vs_shadow, Bank& ps_shadow, bool valid, bool candidate) {
  const auto vi = Changed(vs.data() + 1, vs_shadow.data() + 1, valid, draw.vs_dirty);
  const auto pi = Changed(ps.data() + 1, ps_shadow.data() + 1, valid, draw.ps_dirty);
  const auto layout = ComputeDrawLayout(0, uint32_t(vi.size()), uint32_t(pi.size()), 0);
  // Offset by one so the helper must handle unaligned record, bank and shadow.
  std::vector<uint8_t> bytes(layout.payload_bytes + 1, 0xa5);
  uint8_t* payload = bytes.data() + 1;
  // Keep the record representation identical around the part being changed.
  DrawRecord record{};
  record.primitive = draw.primitive;
  record.vs_delta_count = uint16_t(vi.size());
  record.ps_delta_count = uint16_t(pi.size());
  std::memset(record.fetch, draw.value, sizeof(record.fetch));
  std::memset(record.registers, draw.value ^ 0x55, sizeof(record.registers));
  std::memcpy(payload, &record, sizeof(record));
  if (!vi.empty()) std::memcpy(payload + layout.vs_indices, vi.data(), vi.size());
  if (!pi.empty()) std::memcpy(payload + layout.ps_indices, pi.data(), pi.size());
  if (candidate) {
    CopyChangedConstantBlocks(vs.data() + 1, vs_shadow.data() + 1, vi.data(), vi.size(),
                              payload + layout.vs_blocks);
    CopyChangedConstantBlocks(ps.data() + 1, ps_shadow.data() + 1, pi.data(), pi.size(),
                              payload + layout.ps_blocks);
  } else {
    OldCopy(vs.data() + 1, vs_shadow.data() + 1, vi, payload + layout.vs_blocks);
    OldCopy(ps.data() + 1, ps_shadow.data() + 1, pi, payload + layout.ps_blocks);
  }
  return bytes;
}
}  // namespace

int main() {
  Bank vs{}, ps{}, old_vs{}, old_ps{}, new_vs{}, new_ps{};
  for (uint32_t i = 0; i < guest::kConstantBankBytes; ++i) {
    vs[i + 1] = uint8_t(i * 17 + 3);
    ps[i + 1] = uint8_t(i * 11 + 7);
  }
  bool valid = false;
  for (size_t i = 0; i < std::size(kDraws); ++i) {
    const auto& draw = kDraws[i];
    if (draw.changed_vs >= 0) vs[1 + draw.changed_vs * kBlockBytes + 9] ^= draw.value;
    if (draw.changed_ps >= 0) ps[1 + draw.changed_ps * kBlockBytes + 47] ^= draw.value;
    const auto old_record = Write(draw, vs, ps, old_vs, old_ps, valid, false);
    const auto new_record = Write(draw, vs, ps, new_vs, new_ps, valid, true);
    if (old_record != new_record || old_vs != new_vs || old_ps != new_ps) {
      std::printf("draw %zu: record or shadow differs\n", i);
      return 1;
    }
    valid = true;
  }
  std::printf("%zu recorded draws: records and shadows match\n", std::size(kDraws));
  return 0;
}
