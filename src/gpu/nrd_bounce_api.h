#pragma once

#include <cstdint>

namespace plume {
struct RenderDevice;
struct RenderCommandList;
struct RenderTexture;
struct RenderTextureView;
}

namespace mcla::gpu {

// The two sides use the same Plume C++ ABI. All allocations returned here go
// back to the component for destruction, before its module is unloaded.
struct NrdBounceImage {
  plume::RenderTexture* texture;
  const plume::RenderTextureView* view;
};
enum class NrdBounceHistory : uint32_t { kContinue, kRestart, kClearAndRestart };
struct NrdBounceConfig {
  uint16_t width, height;
  bool spirv, spherical_harmonics;
  float hit_distance[3];
};
struct NrdBounceFrame {
  const float* projection;
  const float* view;
  const float* previous_projection;
  const float* previous_view;
  const float* jitter;
  const float* previous_jitter;
  uint16_t width, height;
  uint32_t index;
  float milliseconds;
  NrdBounceHistory history;
};
struct NrdBounceDispatchApi {
  const char* plume_abi;
  void* (*create)(plume::RenderDevice&, const NrdBounceConfig&) noexcept;
  void (*destroy)(void*) noexcept;
  // motion, packed normal, view Z, SH0 input/output, SH1 input/output.
  void* (*record)(void*, plume::RenderCommandList&, const NrdBounceFrame&, const NrdBounceImage (&)[7]) noexcept;
  void (*submitted)(void*) noexcept;
  void (*release)(void*) noexcept;
};
using NrdBounceDispatchExport = const NrdBounceDispatchApi* (*)() noexcept;
// V2 shader variants: pack, single-sample resolve, multisample resolve.
using NrdBounceShaderExport = const void* (*)(uint32_t resolve, uint32_t spirv, uint32_t* bytes) noexcept;
}  // namespace mcla::gpu
