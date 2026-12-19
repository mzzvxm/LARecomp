#include "output_memory.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>

using namespace mcla::gpu::output_memory;

int main() {
  unsigned checks = 0, failures = 0;
  const auto check = [&](bool ok, const char* name) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL: %s\n", name); }
  };
  struct Size { uint32_t w, h, sw, sh; };
  // Quality's measured 4K and 6K inputs, plus a 5K grid input.
  constexpr std::array sizes = {Size{3840, 2160, 2560, 1440},
                                Size{5120, 2880, 3392, 1908},
                                Size{6016, 3384, 4032, 2268}};
  uint64_t previous = 0;
  for (const Size s : sizes) {
    Request r{s.w, s.h, s.sw, s.sh, 1, 4, true, false};
    const Estimate off = EstimateFor(r);
    const uint64_t out = uint64_t(s.w) * s.h;
    const uint64_t scene = uint64_t(s.sw) * s.sh;
    check(off.valid && off.edram == out * 136 + scene * 32, "EDRAM allowance");
    check(off.resolves == out * 48, "output-sized resolve products allowance");
    check(off.layers == out * 16, "frame layers and composed present");
    check(off.presentation == out * 72, "HDR, gamma and FSR1 presentation images");
    check(off.upscaler == out * 72 + scene * 24, "upscaler output, history and masks");
    const uint64_t raw = off.edram + off.resolves + off.layers + off.presentation + off.upscaler;
    check(off.total() == raw + (raw * 15 + 9999) / 10000, "measured alignment margin");
    check(off.generation == 0 && off.total() > previous, "larger outputs require more memory");
    previous = off.total();
    r.frame_generation = true;
    const Estimate on = EstimateFor(r);
    check(on.generation == out * 152 && on.total() > off.total(), "frame generation and four present pairs");
    r.present_width = s.w + 256;
    r.present_height = s.h;
    check(EstimateFor(r).generation == on.generation + uint64_t(256) * s.h * 64,
          "wider swap-chain images use the full window size");
    r.present_width = r.present_height = 0;
    constexpr uint64_t budget = 20ull << 30;
    const uint64_t ceiling = budget - budget / 10;
    check(Fits(ceiling - on.total(), budget, on), "fits at the budget boundary");
    check(!Fits(ceiling - on.total() + 1, budget, on), "existing use counts against the limit");
    check(!Fits(0, on.total(), on), "the ten percent margin is required");
    r.scene_samples = 4;
    check(EstimateFor(r).edram > on.edram, "MSAA increases scene target cost");
    check(EstimateFor(r).upscaler == out * 72 + scene * 48, "MSAA increases coverage cost");
    r.upscaler = false;
    check(EstimateFor(r).upscaler == 0, "no upscaler needs no scaler allowance");
  }
  Request r{3840, 2160, 2560, 1440, 1, 4, true, true};
  check(!Fits(0, 0, EstimateFor(r)), "an unknown budget cannot approve a large output");
  r.output_width = 0;
  check(!Fits(0, 20ull << 30, EstimateFor(r)), "a zero output is invalid");
  r = {3840, 2160, 2560, 1440, 1, 0, true, true};
  check(!Fits(0, 20ull << 30, EstimateFor(r)), "frame generation needs present pairs");
  r = {3840, 2160, 2560, 1440, 1, 4, true, true, 5120, 0};
  check(!Fits(0, 20ull << 30, EstimateFor(r)), "partial present size cannot approve an output");
  constexpr uint32_t max = std::numeric_limits<uint32_t>::max();
  r = {max, max, max, max, max, max, true, true};
  check(EstimateFor(r).total() == std::numeric_limits<uint64_t>::max(), "arithmetic saturates");
  check(!Fits(0, std::numeric_limits<uint64_t>::max(), EstimateFor(r)), "overflow never approves an output");
  std::printf("output_memory_test: %u checks, %u failures\n", checks, failures);
  return failures ? 1 : 0;
}
