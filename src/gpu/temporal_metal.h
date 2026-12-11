#pragma once

#include "temporal_backend.h"

namespace mcla::gpu {

// The test entry point accepts the same Plume device without constructing a game Device.
std::unique_ptr<TemporalBackend> MakeMetalBackend();
std::unique_ptr<TemporalBackend> MakeMetalBackendForTest(plume::RenderDevice* device);

}  // namespace mcla::gpu
