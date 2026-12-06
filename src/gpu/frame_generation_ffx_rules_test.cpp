#include "frame_generation_ffx_rules.h"
#include <cstdio>

using namespace mcla::gpu::ffx_fg;

int main() {
  struct Header { Header* pNext = nullptr; } create, version, backend, override_id;
  override_id.pNext = &create;
  LinkDescriptors(create, version, backend, override_id);
  if (create.pNext != &version || version.pNext != &backend || backend.pNext != &override_id ||
      override_id.pNext) {
    std::fputs("frame generation descriptor order is wrong\n", stderr);
    return 1;
  }
  if (RealPresentDeadline(true, 100, 40, 80) != 140 ||
      RealPresentDeadline(false, 100, 40, 80) != 80 ||
      RealPresentDeadline(true, 0, 40, 80) != 80) {
    std::fputs("frame generation real-frame timing is wrong\n", stderr);
    return 1;
  }
  std::puts("FidelityFX frame generation descriptor order and real-frame timing passed");
}
