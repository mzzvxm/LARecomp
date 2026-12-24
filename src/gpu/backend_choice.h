#pragma once
#include <cstdint>
#include <string_view>

namespace mcla::gpu {
enum class Backend : uint8_t { kD3D12, kVulkan, kMetal };
struct CompiledBackends { bool d3d12, vulkan, metal; };
struct BackendChoice {
  Backend requested;
  Backend selected;
  bool known;
  bool available;
  bool automatic;
};

constexpr BackendChoice ChooseBackend(std::string_view text, CompiledBackends compiled) {
  const Backend fallback = compiled.d3d12 ? Backend::kD3D12 :
                           compiled.vulkan ? Backend::kVulkan : Backend::kMetal;
  const bool automatic = text == "auto";
  const bool known = automatic || text == "d3d12" || text == "vulkan";
  const Backend requested = text == "d3d12" ? Backend::kD3D12 :
                            text == "vulkan" ? Backend::kVulkan : fallback;
  const bool available = automatic || (requested == Backend::kD3D12 ? compiled.d3d12 :
                         requested == Backend::kVulkan ? compiled.vulkan : compiled.metal);
  return {requested, known && available ? requested : fallback, known, available, automatic};
}

// Why graphics_backend = "auto" leaves D3D12 for Vulkan on Windows, from what DXGI says about the
// GPU that will render.
enum class AutoVulkan : uint8_t {
  kNo,
  // An NVIDIA GPU with no display output (a hybrid laptop), where D3D12 presents with pauses.
  kHybridNvidia,
  // Intel Arc, where players see broken textures and foliage with D3D12. Intel's UHD and Iris
  // graphics render correctly there and keep it.
  kIntelArc,
};

// An Intel Arc adapter, by the name DXGI or Vulkan gives. The one rule for what is done for Arc.
constexpr bool IsIntelArc(uint32_t vendor_id, std::string_view name) {
  return vendor_id == 0x8086 && name.find("Arc") != std::string_view::npos;
}

constexpr AutoVulkan AutoVulkanFor(uint32_t vendor_id, std::string_view name, bool has_outputs) {
  if (vendor_id == 0x10DE && !has_outputs) {
    return AutoVulkan::kHybridNvidia;
  }
  if (IsIntelArc(vendor_id, name)) {
    return AutoVulkan::kIntelArc;
  }
  return AutoVulkan::kNo;
}
}  // namespace mcla::gpu
