// Check the renderer's actual viewport and scissor at screen-sized scales.
#include "viewport.h"

#include <cmath>
#include <cstdint>
#include <cstdio>

namespace {

using namespace mcla::gpu;

XenosState Pass(float width, float height) {
  XenosState state{};
  state.surface_pitch = uint32_t(width);
  state.vte.vport_x_scale_ena = 1;
  state.vte.vport_y_scale_ena = 1;
  state.vte.vport_x_offset_ena = 1;
  state.vte.vport_y_offset_ena = 1;
  state.viewport[0] = width / 2;
  state.viewport[1] = width / 2;
  state.viewport[2] = -height / 2;
  state.viewport[3] = height / 2;
  state.vtx.pix_center = rex::xenos::PixelCenter::kD3DZero;
  return state;
}

// Where a vertex lands on the target, in host pixels, on the 1/256 grid the
// rasterizer snaps to. `axis` 0 is x, 1 is y.
double Screen(const ViewportInfo& v, int axis, float ndc) {
  const float origin = axis ? v.viewport.y : v.viewport.x;
  const float extent = axis ? v.viewport.height : v.viewport.width;
  const float host = ndc * v.ndc_scale[axis] + v.ndc_offset[axis];
  // The target's rows run downwards, NDC's +Y upwards.
  const double from_origin = (axis ? 1.0 - double(host) : double(host) + 1.0) * extent * 0.5;
  return std::round((origin + from_origin) * 256.0) / 256.0;
}

// A full-target rectangle with texture coordinates 0..1 reading a picture of
// the target's own size: every pixel's read must be clear of a texel border, by
// more than the sampler's 1/256 steps can lose, and at 100% be its own texel.
int RectangleReads() {
  int failures = 0;
  struct Size { float width, height; };
  constexpr Size sizes[] = {{1280, 720}, {640, 360}, {320, 180}};
  constexpr uint32_t scales[] = {20, 25, 30, 40, 60};  // 100% to 300%
  for (const Size& size : sizes) {
    for (const uint32_t n : scales) {
      const Scale scale{n};
      const XenosState state = Pass(size.width, size.height);
      ViewportInfo v = ComputeViewport(state, false, scale);
      NudgeRectangle(state, scale, v);
      for (int axis = 0; axis < 2; ++axis) {
        // Guest NDC: -1 is left, +1 is top.
        const double first = Screen(v, axis, axis ? 1.0f : -1.0f);
        const double last = Screen(v, axis, axis ? -1.0f : 1.0f);
        const uint32_t texels = scale.Edge(uint32_t(axis ? size.height : size.width));
        int bad = 0;
        for (uint32_t p = 1; p + 1 < texels; ++p) {
          const double texel = (p + 0.5 - first) / (last - first) * texels;
          const double inside = texel - std::floor(texel);
          if (inside < 1.0 / 512 || inside > 1.0 - 1.0 / 512 ||
              (n == Scale::kDenominator && uint32_t(std::floor(texel)) != p)) {
            ++bad;
          }
        }
        if (bad) {
          std::printf("FAIL %.0fx%.0f at %.2f, axis %d: %d reads on a texel border or off their texel\n",
                      size.width, size.height, scale.value(), axis, bad);
          ++failures;
        }
      }
    }
  }
  return failures;
}

// A rectangle anywhere, edges on pixel centres included, covers the same pixels
// as before, and nothing in it moves by more than the nudge.
int RectangleCoverage() {
  int failures = 0;
  const XenosState state = Pass(1280, 720);
  const Scale scale{Scale::kDenominator};
  const ViewportInfo before = ComputeViewport(state, false, scale);
  ViewportInfo after = before;
  NudgeRectangle(state, scale, after);
  constexpr float edges[] = {-0.5f, 0.0f, 37.25f, 100.0f, 255.5f, 359.0f, 719.5f, 720.0f};
  for (int axis = 0; axis < 2; ++axis) {
    for (const float guest : edges) {
      const float ndc = axis ? 1.0f - guest / 360.0f : guest / 640.0f - 1.0f;
      const double old_edge = Screen(before, axis, ndc);
      const double new_edge = Screen(after, axis, ndc);
      // The first pixel whose centre is at or past the edge (top-left rule):
      // where a left or top edge starts and the opposite one stops.
      if (std::ceil(old_edge - 0.5) != std::ceil(new_edge - 0.5) ||
          std::abs(old_edge - new_edge) > kRectangleSampleNudge) {
        std::printf("FAIL axis %d edge %.2f: %.6f became %.6f\n", axis, guest, old_edge, new_edge);
        ++failures;
      }
    }
  }
  XenosState halves = state;
  halves.vtx.pix_center = rex::xenos::PixelCenter::kOGLHalf;
  ViewportInfo untouched = ComputeViewport(halves, false, scale);
  const float x = untouched.ndc_offset[0], y = untouched.ndc_offset[1];
  NudgeRectangle(halves, scale, untouched);
  if (untouched.ndc_offset[0] != x || untouched.ndc_offset[1] != y) {
    std::printf("FAIL pixel centres at halves: the rectangle was moved\n");
    ++failures;
  }
  return failures;
}

}  // namespace

int main() {
  using namespace mcla::gpu;
  XenosState state{};
  state.surface_pitch = 1280;
  state.vte.vport_x_scale_ena = 1;
  state.vte.vport_y_scale_ena = 1;
  state.vte.vport_x_offset_ena = 1;
  state.vte.vport_y_offset_ena = 1;
  state.viewport[0] = 640.0f;
  state.viewport[1] = 640.0f;
  state.viewport[2] = 360.0f;
  state.viewport[3] = 360.0f;
  state.scissor_br = 1280u | (720u << 16);
  struct Case { uint32_t scale, width, height; };
  constexpr Case cases[] = {{60, 3840, 2160}, {72, 4608, 2592},
                            {80, 5120, 2880}, {94, 6016, 3384},
                            {120, 7680, 4320}};
  int failures = 0;
  for (const Case& c : cases) {
    const auto viewport = ComputeViewport(state, false, Scale{c.scale}).viewport;
    const auto scissor = ComputeScissor(state, 720, Scale{c.scale});
    if (viewport.x != 0 || viewport.y != 0 || viewport.width != float(c.width) ||
        viewport.height != float(c.height) || scissor.left != 0 || scissor.top != 0 ||
        scissor.right != int32_t(c.width) || scissor.bottom != int32_t(c.height)) {
      std::printf("FAIL %ux%u: viewport %.0f,%.0f %.0fx%.0f; scissor %d,%d %d,%d\n",
                  c.width, c.height, viewport.x, viewport.y, viewport.width, viewport.height,
                  scissor.left, scissor.top, scissor.right, scissor.bottom);
      ++failures;
    }
  }
  failures += RectangleReads() + RectangleCoverage();
  std::printf("viewport scale: %zu sizes, %d failed\n", sizeof(cases) / sizeof(cases[0]), failures);
  return failures ? 1 : 0;
}
