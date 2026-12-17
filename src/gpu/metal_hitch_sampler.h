#pragma once

#include <cstdint>

namespace mcla::gpu::metal_hitch_sampler {
inline bool ShouldCapture(uint64_t wall_us, uint64_t cpu_us) {
  return wall_us >= 100000 || (wall_us >= 40000 && cpu_us >= 30000);
}
inline bool ShouldReportFrame(uint64_t wall_us) { return wall_us >= 100000; }
void Start();
void Stop();
void RenderFrame(uint64_t frame);
void BeginGuest();
void EndGuest();
}
