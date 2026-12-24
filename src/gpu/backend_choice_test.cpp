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
  // What "auto" moves to Vulkan on Windows: a GPU's vendor, DXGI name and whether it drives a display.
  constexpr uint32_t nvidia = 0x10DE, amd = 0x1002, intel = 0x8086;
  if (AutoVulkanFor(intel, "Intel(R) Arc(TM) A750 Graphics", true) != AutoVulkan::kIntelArc) return 11;
  if (AutoVulkanFor(intel, "Intel(R) Arc(TM) A770 Graphics", false) != AutoVulkan::kIntelArc) return 12;
  if (AutoVulkanFor(intel, "Intel(R) UHD Graphics", true) != AutoVulkan::kNo) return 13;
  if (AutoVulkanFor(intel, "Intel(R) Iris(R) Xe Graphics", true) != AutoVulkan::kNo) return 14;
  if (AutoVulkanFor(nvidia, "NVIDIA GeForce RTX 4080 Laptop GPU", false) != AutoVulkan::kHybridNvidia) return 15;
  if (AutoVulkanFor(nvidia, "NVIDIA GeForce RTX 4080", true) != AutoVulkan::kNo) return 16;
  if (AutoVulkanFor(amd, "AMD Radeon RX 7800 XT", false) != AutoVulkan::kNo) return 17;
}
