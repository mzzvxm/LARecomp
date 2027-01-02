#include "metal_auto_hardware.h"

#include <plume_render_interface.h>
#include <cstdio>
#include <memory>

namespace plume { std::unique_ptr<RenderInterface> CreateMetalInterface(); }

int main() {
  using namespace mcla::gpu;
  if (MetalGenerationFromName("Apple M1") != 1 || MetalGenerationFromName("Apple M4 Pro") != 4 ||
      MetalGenerationFromName("Apple M5 Pro") != 5 || MetalGenerationFromName("Apple M9 Max") != 9 ||
      MetalGenerationFromName("unknown") != 0) {
    std::puts("FAIL: Metal device name generation");
    return 1;
  }
  const auto fallback = ReadMetalAutoHardware(nullptr);
  if (fallback.cores != 10 || fallback.generation != 4 || !fallback.assumed_cores || !fallback.assumed_generation) {
    std::puts("FAIL: Metal device query fallback");
    return 1;
  }
  auto from_family = fallback;
  from_family.assumed_generation = false;
  from_family.family_generation = true;
  if (std::string_view(MetalAutoGenerationSource(fallback)) != " assumed" ||
      std::string_view(MetalAutoGenerationSource(from_family)) != " from Metal family") {
    std::puts("FAIL: Metal GPU generation fallback reporting");
    return 1;
  }
  auto api = plume::CreateMetalInterface();
  auto device = api ? api->createDevice() : nullptr;
  if (!device) {
    std::puts("FAIL: Metal device unavailable");
    return 1;
  }
  const auto actual = ReadMetalAutoHardware(device.get());
  std::printf("Metal device: %s, generation %u, GPU cores %u (assumed: %d/%d)\n",
              actual.name.c_str(), actual.generation, actual.cores,
              actual.assumed_generation, actual.assumed_cores);
  if (actual.name == "Apple M4" && (actual.generation != 4 || actual.cores != 10 || actual.assumed_cores)) {
    std::puts("FAIL: Apple M4 GPU query");
    return 1;
  }
  std::puts("PASS: Metal GPU identification");
  return 0;
}
