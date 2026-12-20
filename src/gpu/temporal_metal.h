#pragma once

#include "temporal_backend.h"
#include <functional>

namespace mcla::gpu {

std::unique_ptr<TemporalBackend> MakeMetalBackend(Device& device);
// Test entry points accept a Plume device without constructing a game renderer.
std::unique_ptr<TemporalBackend> MakeMetalBackendForTest(
    plume::RenderDevice* device, std::function<void(uint32_t, uint32_t)> scaler_failure = {},
    bool refuse_scaler = false);
std::unique_ptr<TemporalBackend> MakeRecordedMetalBackendForTest(
    plume::RenderDevice* native_device, Device& device, bool refuse_scaler);

}  // namespace mcla::gpu
