#pragma once

#include <cstdint>

namespace mcla::gpu::metal_hitch_sampler {
inline bool ShouldCapture(uint64_t wall_us, uint64_t cpu_us) {
  return wall_us >= 100000 || (wall_us >= 40000 && cpu_us >= 30000);
}
inline bool ShouldReportFrame(uint64_t wall_us) { return wall_us >= 100000; }
// Read and resume remain paired even when the read itself fails. A long stall
// retains only its last eight stack samples and suspends the thread about every
// 10 ms while the stall lasts.
template <typename Suspend, typename Read, typename Resume>
bool WithSuspended(Suspend suspend, Read read, Resume resume) {
  if (!suspend()) return false;
  read();
  return resume();
}
void Start();
void Stop();
void RenderFrame(uint64_t frame);
void BeginGuest();
void EndGuest();
}
