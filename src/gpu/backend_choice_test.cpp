#include "backend_choice.h"

using namespace mcla::gpu;
int main() {
  constexpr CompiledBackends windows{true, true, false}, linux{false, true, false}, mac{false, false, true};
  if (ChooseBackend("auto", windows).selected != Backend::kD3D12) return 1;
  if (ChooseBackend("vulkan", windows).selected != Backend::kVulkan) return 2;
  if (ChooseBackend("auto", linux).selected != Backend::kVulkan) return 3;
  if (ChooseBackend("d3d12", linux).available) return 4;
  if (ChooseBackend("auto", mac).selected != Backend::kMetal) return 5;
  if (ChooseBackend("d3d12", mac).selected != Backend::kMetal || ChooseBackend("d3d12", mac).available) return 6;
  if (ChooseBackend("vulkan", mac).selected != Backend::kMetal || ChooseBackend("vulkan", mac).available) return 7;
  if (ChooseBackend("metal", mac).known || ChooseBackend("", mac).known) return 8;
}
