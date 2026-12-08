#pragma once

#include "nrd_bounce_api.h"

namespace mcla::gpu {

struct NrdSigmaDispatchApi {
  const char* plume_abi;
  void* (*create)(plume::RenderDevice&, uint16_t width, uint16_t height, bool spirv) noexcept;
  void (*destroy)(void*) noexcept;
  // Motion, packed normal/roughness, signed view Z, R16F penumbra, encoded R8 shadow.
  void* (*record)(void*, plume::RenderCommandList&, const NrdBounceFrame&, const float (&to_light)[3],
                  const NrdBounceImage (&)[5]) noexcept;
  void (*submitted)(void*) noexcept;
  void (*release)(void*) noexcept;
};
using NrdSigmaDispatchExport = const NrdSigmaDispatchApi* (*)() noexcept;
using NrdSigmaShaderExport = const void* (*)(uint32_t resolve, uint32_t spirv, uint32_t* bytes) noexcept;

}  // namespace mcla::gpu
