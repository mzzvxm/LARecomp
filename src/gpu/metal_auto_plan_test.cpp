#include "metal_auto_plan.h"

#include <cstdio>

using namespace mcla::gpu;
using namespace mcla::gpu::metal_auto;

int main() {
  const UpscaleExtent guest{1280, 720};
  const auto four_k = Candidates(Scale{60}, guest, 1.0, 3.0, 31);
  const auto qhd = Candidates(Scale{40}, guest, 1.0, 3.0, 31);
  const auto limited = Candidates(Scale{60}, guest, 1.0, 3.0, 3);
  if (four_k[1].scene_width != 2560 || four_k[1].scene_height != 1440 ||
      !four_k[4].supported || qhd[4].scene_width != 832 || qhd[4].scene_height != 468 ||
      qhd[4].supported || limited[2].supported || !limited[1].supported) {
    std::puts("FAIL: MetalFX automatic sizing or supported modes");
    return 1;
  }
  // Exercise the same measured M4 model and the candidates used by Auto.
  // The 4K Ultra candidate is 1280x720; 1440p Quality is 1728x972.
  const auto four_k_choice = Choose(kM4Model, 10, 4, 3840, 2160, 240, four_k);
  const auto qhd_choice = Choose(kM4Model, 10, 4, 2560, 1440, 240, qhd);
  if (!four_k_choice.meets_target || four_k_choice.mode != 4 || four_k_choice.fps != 30 ||
      !qhd_choice.meets_target || qhd_choice.mode != 1 || qhd_choice.fps != 30) {
    std::puts("FAIL: measured M4 automatic mode and frame limit");
    return 1;
  }
  std::puts("M4 3840x2160: Ultra Performance at 30 fps");
  std::puts("M4 2560x1440: Quality at 30 fps");
  struct LargeCase { uint32_t scale, output_w, output_h, quality_w, quality_h; };
  constexpr LargeCase large[] = {{72, 4608, 2592, 3072, 1728},
                                 {80, 5120, 2880, 3392, 1908},
                                 {94, 6016, 3384, 4032, 2268},
                                 {120, 7680, 4320, 5120, 2880}};
  for (const auto& c : large) {
    const auto output = UpscaleSizeAt(Scale{c.scale}, guest);
    const auto options = Candidates(Scale{c.scale}, guest, 1.0, 3.0, 31);
    if (output.width != c.output_w || output.height != c.output_h ||
        options[0].scene_width != c.output_w || options[0].scene_height != c.output_h ||
        options[1].scene_width != c.quality_w || options[1].scene_height != c.quality_h) {
      std::puts("FAIL: large MetalFX output and candidate dimensions");
      return 1;
    }
  }
  std::array<uint32_t, 6> key{3840, 2160, 1280, 720, 240, 31};
  bool has_choice = true;
  int cap = 30, publications = 0;
  const auto publish = [&](int fps) { cap = fps; ++publications; };
  UpscaleMode mode = UpscaleMode::kNativeAa;
  const auto choose = [](UpscaleMode*) { return true; };
  UpdatePath(true, false, mode, UpscaleMode::kQuality, key, has_choice, choose, publish);
  if (!has_choice || key[0] != 3840 || cap != 30 || publications != 0) {
    std::puts("FAIL: active MetalFX lost its automatic choice");
    return 1;
  }
  UpdatePath(false, false, mode, UpscaleMode::kQuality, key, has_choice, choose, publish);
  if (has_choice || key != std::array<uint32_t, 6>{} || cap != 0 || publications != 1) {
    std::puts("FAIL: MetalFX fallback kept its automatic choice or frame cap");
    return 1;
  }
  // Keep a cached rejection so an unsupported size does not log again every frame.
  key = {2560, 1440, 1280, 720, 240, 0};
  UpdatePath(false, false, mode, UpscaleMode::kQuality, key, has_choice, choose, publish);
  if (key[0] != 2560 || publications != 1) {
    std::puts("FAIL: an unavailable mode was repeatedly rechecked");
    return 1;
  }
  key = {2560, 1440, 1280, 720, 240, 15};
  has_choice = true;
  cap = 30;
  UpdatePath(false, true, mode, UpscaleMode::kQuality, key, has_choice,
             [](UpscaleMode*) { return false; }, publish);
  if (has_choice || cap != 0 || publications != 2) {
    std::puts("FAIL: a failed automatic choice did not release the frame cap");
    return 1;
  }
  std::puts("PASS: MetalFX automatic sizing and supported modes");
  return 0;
}
