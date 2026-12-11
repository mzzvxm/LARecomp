#pragma once

#include "nrd_bounce_api.h"

namespace mcla::gpu {

struct NrdOcclusionDispatchApi {
  const char* plume_abi;
  void* (*create)(plume::RenderDevice&, const NrdBounceConfig&) noexcept;
  void (*destroy)(void*) noexcept;
  // Motion, normal/roughness, view Z, normalized hit distance, output.
  void* (*record)(void*, plume::RenderCommandList&, const NrdBounceFrame&, const NrdBounceImage (&)[5]) noexcept;
  void (*submitted)(void*) noexcept;
  void (*release)(void*) noexcept;
};
using NrdOcclusionDispatchExport = const NrdOcclusionDispatchApi* (*)() noexcept;
using NrdOcclusionShaderExport = const void* (*)(uint32_t spirv, uint32_t* bytes) noexcept;
}  // namespace mcla::gpu
