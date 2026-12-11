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
}  // namespace mcla::gpu
