#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numbers>

#include "hlsl_shim.h"

namespace hlsl_shim {
#include "hlsl/rtao_noise.hlsli"
}

int main() {
  using namespace hlsl_shim;
  int checks = 0, failed = 0;
  const auto StarDiscrepancy = [](std::array<float, 16> values) {
    std::sort(values.begin(), values.end());
    double worst = 0.0;
    for (size_t i = 0; i < values.size(); ++i)
      worst = std::max({worst, std::abs(double(i + 1) / values.size() - values[i]), std::abs(values[i] - double(i) / values.size())});
    return worst;
  };
  const auto check = [&](bool ok, const char* what) {
    ++checks;
    if (!ok && ++failed <= 12) std::printf("FAIL: %s\n", what);
  };
  for (int y = 0; y < 32; ++y) {
    for (int x = 0; x < 32; ++x) {
      std::array<int, 4> corner{};
      const auto first = RtAoRayNoise(x, y, 0, 0);
      for (unsigned f = 0; f < 16; ++f) {
        const auto subpixel = RtAoSubpixel(x, y, f);
        check(subpixel < corner.size(), "subpixel index");
        if (subpixel < corner.size()) ++corner[subpixel];
        const auto noise = RtAoRayNoise(x, y, f, 0);
        check(noise.x >= 0 && noise.x < 1 && noise.y >= 0 && noise.y < 1, "uniform domain");
        if (f != 0) check(noise.x != first.x && noise.y != first.y, "noise varies with frame");
      }
      for (int count : corner) check(count >= 2 && count <= 6, "16 frames cover the four corners");
      // The 16 values of a pixel form a low-discrepancy set, at most 0.35 in every lane
      // and both channels. A lane in the low bits (frame x 8 + lane) steps 0.039 a frame and scores 0.41 here.
      for (unsigned ray : {0u, 1u, 2u, 3u}) {
        std::array<float, 16> u{}, v{};
        for (unsigned f = 0; f < 16; ++f) {
          const auto noise = RtAoRayNoise(x, y, f + 5, ray);
          u[f] = noise.x;
          v[f] = noise.y;
        }
        check(StarDiscrepancy(u) <= 0.35 && StarDiscrepancy(v) <= 0.35, "16 frames are a low discrepancy set");
      }
      for (unsigned period : {64u, 128u, 256u, 512u, 1024u, 4096u}) {
        const auto later = RtAoRayNoise(x, y, period, 0);
        check(later.x != first.x && later.y != first.y, "no short period");
      }
      for (unsigned r = 1; r < 4; ++r) {
        const auto other = RtAoRayNoise(x, y, 0, r);
        check(other.x != first.x && other.y != first.y, "ray lanes are distinct");
      }
    }
  }
  check(RtAoNoiseSample(1, 3) == ((3u << 20) | 1u) && RtAoNoiseSample(0x100000, 3) == (3u << 20), "eight lanes above a 20-bit frame");
  check(RtAoNoiseSample(41, 5) + 1 == RtAoNoiseSample(42, 5), "a lane steps one sample a frame");
  // The carrier selects one existing ray. Its share must converge to the
  // bounded visibility of all strata at each pixel, not just across the tile.
  for (unsigned rays : {2u, 3u, 4u}) {
    for (int y = 0; y < 32; y += 8) for (int x = 0; x < 32; x += 8) {
      for (float height : {0.1f, 0.25f, 0.5f}) {
        double all = 0.0, selected = 0.0;
        constexpr unsigned frames = 8192;
        for (unsigned f = 0; f < frames; ++f) {
          const unsigned pick = RtAoDistancePick(x, y, f, rays);
          for (unsigned k = 0; k < rays; ++k) {
            const auto noise = RtAoRayNoise(x, y, f, k);
            const float above = std::sqrt(1.0f - (float(k) + noise.y) / float(rays));
            const float u = (float((k * 3u + 1u) % rays) +
                             std::fmod(noise.y * 5.0f + noise.x * 3.0f, 1.0f)) / float(rays);
            const bool hit = height < above * (1.0f - std::sqrt(u));
            all += hit ? 1.0 / double(rays) : 0.0;
            if (pick == k) selected += hit ? 1.0 : 0.0;
          }
        }
        check(std::abs(all - selected) / frames < 0.035, "selected ray keeps per-pixel bounded visibility");
      }
    }
  }
  // Low-frequency peaks would draw broad stripes. Test both channels in two
  // frames, over the noise's unit-circle embedding, where it is periodic in value.
  for (const unsigned frame : {0u, 1237u}) {
    for (int channel = 0; channel < 2; ++channel) {
      for (int ky = -4; ky <= 4; ++ky) {
        for (int kx = -4; kx <= 4; ++kx) {
          if (kx == 0 && ky == 0) continue;
          double real = 0.0, imaginary = 0.0;
          for (int y = 0; y < 32; ++y) {
            for (int x = 0; x < 32; ++x) {
              const auto v = RtAoRayNoise(x, y, frame, 0);
              const double phase = 2.0 * std::numbers::pi * ((channel == 0 ? v.x : v.y) - (kx * x + ky * y) / 32.0);
              real += std::cos(phase);
              imaginary += std::sin(phase);
            }
          }
          check(std::hypot(real, imaginary) < 90.0, "no prominent low-frequency lattice");
        }
      }
    }
  }
  std::printf("rtao_noise_test: %d checks, %d failed\n", checks, failed);
  return failed != 0;
}
