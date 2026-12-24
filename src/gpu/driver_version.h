#pragma once
// The display driver's version as its maker writes it, for the log.

#include <cstdint>
#include <cstdio>
#include <string>

namespace mcla::gpu {

#if defined(_WIN32)
inline constexpr bool kDriverOnWindows = true;
#else
inline constexpr bool kDriverOnWindows = false;
#endif

// `version` is Plume's RenderDeviceDescription::driverVersion: under D3D12 four 16-bit parts, under Vulkan a 32-bit number each maker packs its own way
// (Intel's two-part packing is its Windows driver's; its Mesa driver uses Vulkan's).
inline std::string DriverVersionText(uint64_t version, bool vulkan, uint32_t vendor_id, bool windows = kDriverOnWindows) {
  char text[64];
  const uint32_t v = uint32_t(version);
  if (!vulkan) {
    std::snprintf(text, sizeof(text), "%u.%u.%u.%u", uint32_t(version >> 48) & 0xFFFF, uint32_t(version >> 32) & 0xFFFF, v >> 16, v & 0xFFFF);
  } else if (vendor_id == 0x10DE) {
    std::snprintf(text, sizeof(text), "%u.%02u", v >> 22, (v >> 14) & 0xFF);
  } else if (vendor_id == 0x8086 && windows) {
    std::snprintf(text, sizeof(text), "%u.%u", v >> 14, v & 0x3FFF);
  } else {
    std::snprintf(text, sizeof(text), "%u.%u.%u", v >> 22, (v >> 12) & 0x3FF, v & 0xFFF);
  }
  return text;
}

}  // namespace mcla::gpu
