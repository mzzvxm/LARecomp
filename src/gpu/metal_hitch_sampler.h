#pragma once

#include <cstdint>

namespace mcla::gpu::metal_hitch_sampler {
void Start();
void Stop();
void RenderFrame(uint64_t frame);
void BeginGuest();
void EndGuest();
}
