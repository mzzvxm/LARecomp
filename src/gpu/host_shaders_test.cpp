#include "host_shaders.h"

#include <cstddef>
#include <cstdio>
#include <cstring>

// The generated lists include the reference .hlsl.dxil.h and .hlsl.spirv.h arrays.
#if defined(LARECOMP_GPU_HAS_D3D12)
#include "host_shader_test_dxil.inc"
#endif
#if defined(LARECOMP_GPU_HOST_SPIRV)
#include "host_shader_test_spirv.inc"
#endif

namespace {

bool CheckBlob(mcla::gpu::HostShaderBlob blob, const void* expected, std::size_t size, const char* stem, const char* format) {
  if (blob.data && blob.size != 0 && blob.size == size && blob.name &&
      std::strcmp(blob.name, stem) == 0 && std::memcmp(blob.data, expected, size) == 0) {
    return true;
  }
  std::fprintf(stderr, "%s (%s): invalid blob, got %llu bytes, expected %zu\n",
               stem, format, static_cast<unsigned long long>(blob.size), size);
  return false;
}

}  // namespace

int main() {
  using namespace mcla::gpu;
  bool ok = true;
  std::size_t checked = 0;
#define MCLA_GPU_CHECK_HOST_SHADER(stem, ext) \
  ok = CheckBlob(MCLA_GPU_HOST_SHADER_BLOB(stem), g_##stem##_##ext, sizeof(g_##stem##_##ext), #stem, #ext) && ok; \
  ++checked;
#if defined(LARECOMP_GPU_HAS_D3D12)
  detail::g_active_backend = Backend::kD3D12;
#include "host_shader_test_dxil.inc"
#endif
#if defined(LARECOMP_GPU_HOST_SPIRV)
#if defined(LARECOMP_GPU_HAS_VULKAN)
  detail::g_active_backend = Backend::kVulkan;
#else
  detail::g_active_backend = Backend::kMetal;
#endif
#include "host_shader_test_spirv.inc"
#endif
#undef MCLA_GPU_CHECK_HOST_SHADER
  if (ok) {
    std::printf("Checked %zu host shader blobs\n", checked);
  }
  return ok ? 0 : 1;
}
