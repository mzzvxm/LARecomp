#include "frame_generation_ffx_rules.h"
#include <cstdio>
#include <initializer_list>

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
  const auto failed_present = [](bool* ok) { *ok = false; return 100; };
  const auto linux_pair = PresentPair<false>(true, 40, 80, failed_present);
  const auto windows_pair = PresentPair<true>(true, 40, 80, failed_present);
  if (linux_pair.real_due != 80 || linux_pair.count_generated ||
      windows_pair.real_due != 140 || !windows_pair.count_generated ||
      RealPresentTiming(false, true, 100, 40, 80).count_generated ||
      RealPresentTiming(true, true, 100, 40, 80).real_due != 140 ||
      RealPresentTiming(true, true, 0, 40, 80).real_due != 80) {
    std::fputs("frame generation deadline or generated count is wrong\n", stderr);
    return 1;
  }
  using namespace std::chrono_literals;
  struct Limit { PacerWait kind; std::chrono::seconds limit; const char* name; };
  for (const Limit test : {Limit{PacerWait::kAcquire, 1s, "acquire"},
                           Limit{PacerWait::kFrameFence, 1s, "frame fence"},
                           Limit{PacerWait::kCopyFence, 1s, "copy fence"},
                           Limit{PacerWait::kDrainFence, 1s, "drain fence"},
                           Limit{PacerWait::kPause, 5s, "pause"},
                           Limit{PacerWait::kStop, 3s, "stop"}}) {
    bool real_only = false;
    auto clock = 0ms;
    const bool ready = WaitOrFallBack(test.kind, [&](auto timeout) {
      clock += timeout;
      return false;
    }, [&] { real_only = true; });
    if (ready || !real_only || clock != test.limit ||
        WaitExpired(test.kind, 0ms, clock - 1ms) || !WaitExpired(test.kind, 0ms, clock)) {
      std::fprintf(stderr, "frame generation %s wait did not fall back at its bound\n", test.name);
      return 1;
    }
  }
  std::puts("FidelityFX frame generation descriptor chain, timing and wait limits passed");
}
