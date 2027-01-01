#include "fg_xess_frame_rules.h"
#include "overlay_blend.h"

#include <array>
#include <cmath>
#include <cstdio>

namespace {

using Rgba = std::array<float, 4>;

// One draw over a target, by the blend the overlay's pipeline is made with.
Rgba Blend(const Rgba& source, const Rgba& target) {
  const plume::RenderBlendDesc desc = mcla::gpu::OverlayBlend();
  const auto factor = [&](plume::RenderBlend f) {
    return f == plume::RenderBlend::ONE ? 1.0f : f == plume::RenderBlend::SRC_ALPHA ? source[3]
           : f == plume::RenderBlend::INV_SRC_ALPHA ? 1.0f - source[3] : NAN;
  };
  Rgba out;
  for (int i = 0; i < 4; ++i) {
    out[i] = source[i] * factor(i < 3 ? desc.srcBlend : desc.srcBlendAlpha) + target[i] * factor(i < 3 ? desc.dstBlend : desc.dstBlendAlpha);
  }
  return out;
}

}  // namespace

int main() {
  using namespace mcla::gpu;
  int failures = 0;
  const auto check = [&](bool pass, const char* name) {
    if (!pass) {
      std::fprintf(stderr, "FAIL %s\n", name);
      ++failures;
    }
  };
  constexpr XessExtent render{1280, 720}, smaller{960, 540};
  check(XessMotionMatches(9, 9, render, render, render), "current render-sized inputs");
  check(!XessMotionMatches(9, 8, render, render, render), "reject the previous frame's inputs");
  check(!XessMotionMatches(9, 9, render, smaller, render), "reject smaller depth");
  check(!XessMotionMatches(9, 9, render, render, smaller), "reject smaller motion");
  check(!XessMotionMatches(9, 9, {}, {}, {}), "reject zero areas");
  check(!XessMotionMatches(9, 9, {0, 720}, {0, 720}, {0, 720}), "reject zero width");
  check(!XessMotionMatches(9, 9, {1280, 0}, {1280, 0}, {1280, 0}), "reject zero height");

  constexpr XessGeometry fitted{render, {1920, 1080}, {320, 180, 1280, 720}};
  constexpr XessInputHistory previous{9, fitted};
  check(!previous.ResetFor(10, fitted, false), "history continues with the next matching frame");
  check(previous.ResetFor(10, fitted, true), "reset on camera cut");
  check(previous.ResetFor(11, fitted, false), "reset after a missed frame");
  check(XessInputHistory{}.ResetFor(10, fitted, false), "reset after a skipped present");
  check(XessInputHistory{0, fitted}.ResetFor(1, fitted, false), "a missing previous frame always resets");
  check(previous.ResetFor(10, {render, {1920, 1080}, {321, 180, 1280, 720}}, false), "reset after region moves");
  check(previous.ResetFor(10, {smaller, fitted.output, fitted.region}, false), "reset after render size changes");
  check(previous.ResetFor(10, {render, {1600, 900}, fitted.region}, false), "reset after output size changes");

  const temporal::Mat4 matrix{{{1.0, 2.5, 3.0, 4.0}, {5.0, 6.0, 7.0, 8.0},
                               {9.0, 10.0, 11.0, 12.0}, {13.0, 14.0, 15.0, 16.0}}};
  check(XessRowMajor(matrix) == std::array{1.f, 2.5f, 3.f, 4.f, 5.f, 6.f, 7.f, 8.f,
                                           9.f, 10.f, 11.f, 12.f, 13.f, 14.f, 15.f, 16.f},
        "camera constants retain row-major order");
  // The overlay in the generated frames: a card's backing and its text, over a HUD that is itself a layer with coverage (premultiplied).
  // Drawn on the picture it must look as when drawn into the layer and the layer then laid over the picture.
  constexpr float scene[3] = {0.2f, 0.6f, 0.9f};
  constexpr Rgba hud{0.3f, 0.15f, 0.0f, 0.5f}, backing{0.0f, 0.0f, 0.0f, 0.6f}, text{1.0f, 1.0f, 1.0f, 0.8f};
  Rgba picture{0, 0, 0, 1}, layer = hud;
  for (int i = 0; i < 3; ++i) picture[i] = hud[i] + scene[i] * (1.0f - hud[3]);
  picture = Blend(text, Blend(backing, picture));
  layer = Blend(text, Blend(backing, layer));
  check(picture[3] == 1.0f, "the back buffer stays opaque");
  for (int i = 0; i < 3; ++i) {
    check(std::abs(layer[i] + scene[i] * (1.0f - layer[3]) - picture[i]) < 1e-6f, "the layer over the picture matches the overlay drawn on it");
  }
  const Rgba alone = Blend(text, Rgba{});
  check(alone[3] == text[3] && alone[0] == text[0] * text[3], "a lone glyph in an empty layer");

  std::printf("XeSS frame inputs: %d failure(s)\n", failures);
  return failures != 0;
}
