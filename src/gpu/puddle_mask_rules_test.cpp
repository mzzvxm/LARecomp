#include "puddle_mask_rules.h"

#include <array>
#include <cstdio>
#include <vector>

using namespace mcla::gpu::puddle_mask;

int main() {
  int checks = 0, failed = 0;
  const auto check = [&](bool ok, const char* label) {
    ++checks;
    if (!ok) { ++failed; std::printf("FAIL %s\n", label); }
  };
  std::array<float, 256> values{};
  for (size_t i = 0; i < values.size(); ++i) values[i] = float(i) / 255.0f;
  auto add = [&](Census& c, const std::vector<uint8_t>& bytes, uint32_t w, uint32_t h, uint32_t p) {
    return AddMip(c, bytes, w, h, p, 2, values);
  };
  Census high;
  std::vector<uint8_t> constant(3 * 5 * 4, 200);
  check(add(high, constant, 3, 5, 12) && high.Selected(), "odd-sized constant high mask");
  Census patch;
  std::vector<uint8_t> local(5 * 4, 0);
  local[2] = 255; local[6] = 255;
  check(add(patch, local, 5, 1, 20) && !patch.Selected(), "local puddles remain local");
  local[10] = 255;
  Census boundary;
  check(add(boundary, local, 5, 1, 20) && boundary.Selected(), "sixty percent is included");
  Census dry;
  std::vector<uint8_t> one(4, 0);
  check(add(dry, one, 1, 1, 4) && !dry.Selected(), "single dry texel");
  Census mip;
  std::vector<uint8_t> top(4, 255), lower(8, 0);
  check(add(mip, top, 1, 1, 4) && add(mip, lower, 2, 1, 8) && !mip.Selected(), "all sampled mip texels count");
  Census threshold;
  std::vector<uint8_t> exact(4, 102);
  check(add(threshold, exact, 1, 1, 4) && !threshold.Selected(), "0.4 itself is not above 0.4");
  Census invalid;
  check(!add(invalid, one, 3, 1, 12) && !invalid.Selected(), "truncated input fails open");
  Census converted;
  values[200] = 0.2f;
  one.assign(4, 200);
  check(add(converted, one, 1, 1, 4) && !converted.Selected(), "decoded channel values are used");
  Census single_channel;
  std::vector<uint8_t> r8(15, 255);
  check(AddMip(single_channel, r8, 3, 5, 3, 0, values, 1) && single_channel.Selected(), "odd single-channel texture");
  FallbackCounts fallback{};
  for (size_t i = 0; i < fallback.size(); ++i) CountFallback(fallback, Fallback(i));
  CountFallback(fallback, Fallback::kResolve);
  check(fallback == FallbackCounts{1, 2, 1, 1}, "fallbacks count each draw by reason");
  Memo memo;
  int decodes = 0;
  const auto fail_decode = [&]() { ++decodes; return Verdict{false, Fallback::kUnavailable}; };
  check(!memo.Get(1, 2, true, fail_decode).selected && !memo.Get(1, 2, true, fail_decode).selected && decodes == 1,
        "failed census is decoded once for the same texture version");
  memo.Get(2, 2, true, fail_decode);
  memo.Get(2, 3, true, fail_decode);
  memo.Get(2, 3, false, fail_decode);
  check(decodes == 4, "version, signature and watch mode invalidate the census");
  std::printf("Puddle mask: %d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
