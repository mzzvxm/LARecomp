#pragma once
// The Windows-only process side of the Vulkan start guard (vulkan_start.cpp,
// backend_vulkan.cpp).

#if defined(_WIN32)
#include <string>

#include "vulkan_start.h"

namespace mcla::gpu {

// Process-local environment only: no system or user setting changes. Returns true when it set
// the AMD switchable-graphics layer's disable variable; leaves an explicit value alone.
bool ApplyVulkanStartEnvironment();

// Starts this executable with the child probe flag and waits for it. `detail` receives the exit
// code or the reason the check could not run, for the log.
vulkan_start::ProbeStatus ProbeVulkanStartInChild(std::string* detail);

// The child side: makes a Vulkan instance and device in this process. True when it succeeded.
bool RunVulkanStartProbeChild();

}  // namespace mcla::gpu
#endif  // _WIN32
