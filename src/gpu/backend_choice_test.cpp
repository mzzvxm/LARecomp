#include "backend_choice.h"

using namespace mcla::gpu;
int main() {
  constexpr CompiledBackends windows_build{true, true, false}, linux_build{false, true, false}, mac_build{false, false, true};
  if (ChooseBackend("auto", windows_build).selected != Backend::kD3D12) return 1;
  if (ChooseBackend("vulkan", windows_build).selected != Backend::kVulkan) return 2;
  if (ChooseBackend("d3d12", windows_build).selected != Backend::kD3D12 || !ChooseBackend("d3d12", windows_build).available) return 9;
  if (ChooseBackend("unknown", windows_build).known || ChooseBackend("unknown", windows_build).selected != Backend::kD3D12) return 10;
  if (ChooseBackend("auto", linux_build).selected != Backend::kVulkan) return 3;
  if (ChooseBackend("d3d12", linux_build).available) return 4;
  if (ChooseBackend("auto", mac_build).selected != Backend::kMetal) return 5;
  if (ChooseBackend("d3d12", mac_build).selected != Backend::kMetal || ChooseBackend("d3d12", mac_build).available) return 6;
  if (ChooseBackend("vulkan", mac_build).selected != Backend::kMetal || ChooseBackend("vulkan", mac_build).available) return 7;
  if (ChooseBackend("metal", mac_build).known || ChooseBackend("", mac_build).known) return 8;
}
