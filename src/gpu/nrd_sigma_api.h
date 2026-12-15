#pragma once

#include "nrd_bounce_api.h"

#include <array>
#include <cmath>
#include <cstddef>

namespace mcla::gpu {

inline bool IsSigmaUnitDirection(const float (&direction)[3]) {
  const float square = direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2];
  return std::abs(square - 1.0f) <= 1e-4f;
}

// Both the city trace and this column-major NRD view matrix use positive view Z.
// The inverse rotation is the transpose of the orthonormal world-to-view basis.
inline bool SigmaWorldDirection(const std::array<float, 16>& world_to_view, const float* view_direction,
                                float (&world_direction)[3]) {
  for (std::size_t i = 0; i < 3; ++i) {
    world_direction[i] = world_to_view[4 * i] * view_direction[0] + world_to_view[4 * i + 1] * view_direction[1] +
                         world_to_view[4 * i + 2] * view_direction[2];
  }
  const float length = std::hypot(world_direction[0], world_direction[1], world_direction[2]);
  if (!(length > 0.0f) || !std::isfinite(length)) return false;
  for (auto& component : world_direction) component /= length;
  return true;
}

struct NrdSigmaDispatchApi {
  const char* plume_abi;
  void* (*create)(plume::RenderDevice&, uint16_t width, uint16_t height, bool spirv) noexcept;
  void (*destroy)(void*) noexcept;
  // Motion, packed normal/roughness, signed view Z, R16F penumbra, encoded R8 shadow.
  // to_light points toward the light in world space and must have unit length.
  // NRD rotates it with frame.view.
  void* (*record)(void*, plume::RenderCommandList&, const NrdBounceFrame&, const float (&to_light)[3],
                  const NrdBounceImage (&)[5]) noexcept;
  void (*submitted)(void*) noexcept;
  void (*release)(void*) noexcept;
};
using NrdSigmaDispatchExport = const NrdSigmaDispatchApi* (*)() noexcept;
// Optional. Why the instance's last record call returned nothing: text that outlives the instance, or null. A
// component without the export gives the game no reason, and nothing else changes.
using NrdSigmaFailureExport = const char* (*)(void* instance) noexcept;
// Optional, for the debug setting that makes the dispatcher's descriptor sets fail: while `on` is not zero, the instance's record
// calls are refused at their fourth dispatch as if the descriptor heap were full.
using NrdSigmaFaultExport = void (*)(void* instance, uint32_t on) noexcept;
// The history-free entry accepts only CLEAR_AND_RESTART frames. Several lights
// may reuse one instance in command order. Each returned recording lives until its fence.
using NrdSigmaHistoryFreeRecord = decltype(NrdSigmaDispatchApi::record);
// Pack and Resolve bind t0 (signal), t1 (legacy visibility), and u2 (output) in set 0.
// While packing, t1 alpha scales the disc radius; the producer sets its minimum.
// Resolve restores alpha to one.
// Set 1 has a four-byte push constant at binding 0. It is the tangent of the light's angular radius.
using NrdSigmaShaderExport = const void* (*)(uint32_t resolve, uint32_t spirv, uint32_t* bytes) noexcept;

}  // namespace mcla::gpu
