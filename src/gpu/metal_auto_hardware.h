#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace plume { struct RenderDevice; }

namespace mcla::gpu {

// The device name distinguishes M3 from M4, which share a Metal family.
// Future generations use the M4 calibration until they are measured.
inline uint32_t MetalGenerationFromName(std::string_view name) {
  const std::size_t at = name.find("Apple M");
  if (at == std::string_view::npos) return 0;
  std::size_t i = at + sizeof("Apple M") - 1;
  if (i == name.size() || name[i] < '0' || name[i] > '9') return 0;
  uint32_t number = 0;
  while (i < name.size() && name[i] >= '0' && name[i] <= '9') {
    number = number * 10 + uint32_t(name[i++] - '0');
    if (number > 4) return 4;
  }
  return number;
}

struct MetalAutoHardware {
  std::string name;
  uint32_t cores = 10;
  uint32_t generation = 4;
  bool assumed_cores = true;
  bool family_generation = false;
  bool assumed_generation = true;
};

inline const char* MetalAutoGenerationSource(const MetalAutoHardware& hardware) {
  return hardware.assumed_generation ? " assumed" :
         hardware.family_generation ? " from Metal family" : "";
}

// Uses the Metal device's registry ID so another GPU's core count is not used.
MetalAutoHardware ReadMetalAutoHardware(plume::RenderDevice* device);

}  // namespace mcla::gpu
