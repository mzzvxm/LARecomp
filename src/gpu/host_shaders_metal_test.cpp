#include "host_shaders.h"
#include <cstdio>
#include <cstring>

#include "host_shader_test_spirv.inc"

int main() {
  using namespace mcla::gpu;
  detail::g_active_backend = Backend::kMetal;
  bool ok = true;
  size_t checked = 0;
#define MCLA_GPU_CHECK_HOST_SHADER(stem, ext) do { \
  const auto blob = MCLA_GPU_HOST_SHADER_BLOB(stem); \
  ok = ok && blob.data && blob.name && blob.size == sizeof(g_##stem##_##ext) && \
       std::strcmp(blob.name, #stem) == 0 && \
       std::memcmp(blob.data, g_##stem##_##ext, blob.size) == 0; \
  ++checked; \
} while (false);
#include "host_shader_test_spirv.inc"
#undef MCLA_GPU_CHECK_HOST_SHADER
  std::printf("Checked %zu Metal host shader blobs\n", checked);
  return ok && checked > 0 ? 0 : 1;
}
