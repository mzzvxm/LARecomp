#include "metal_frame_generation_fence.h"
#include "metal_frame_generation_history.h"

#include <cstdio>

int main() {
  using mcla::gpu::metal_fg::WaitFence;
  dispatch_semaphore_t fence = dispatch_semaphore_create(0);
  if (!fence) return 2;
  const bool empty_times_out = !WaitFence(fence, 1000000);
  dispatch_semaphore_signal(fence);
  const bool signaled_succeeds = WaitFence(fence, 1000000);
  const bool signal_consumed = !WaitFence(fence, 1000000);
  dispatch_release(fence);
  if (!empty_times_out || !signaled_succeeds || !signal_consumed || WaitFence(nullptr, 0)) {
    std::puts("Metal frame-generation fence failed");
    return 1;
  }
  mcla::gpu::MetalFrameGenerationHistory history;
  if (!history.CanGenerate(true) || history.CanGenerate(false)) {
    std::puts("FAIL: interpolation must be skipped in menus"); return 1;
  }
  for (unsigned reset=0; reset<2; ++reset) {
    for (unsigned frame=0; frame<history.kSuppressedFrames; ++frame) {
      if (!history.SuppressPresent(frame==0)) {
        std::puts("Metal frame interpolation history warm-up ended early"); return 1;
      }
    }
    if (history.SuppressPresent(false)) {
      std::puts("Metal frame interpolation history warm-up ended late"); return 1;
    }
  }
  std::puts("Metal frame-generation fence passed");
  return 0;
}
