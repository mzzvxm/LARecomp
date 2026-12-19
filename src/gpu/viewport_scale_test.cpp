// Check the renderer's actual viewport and scissor at screen-sized scales.
#include "viewport.h"

#include <cstdint>
#include <cstdio>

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
  std::printf("viewport scale: %zu sizes, %d failed\n", sizeof(cases) / sizeof(cases[0]), failures);
  return failures ? 1 : 0;
}
