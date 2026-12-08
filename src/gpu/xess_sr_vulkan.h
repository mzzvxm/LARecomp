#pragma once

#include "vulkan_creation_loader.h"

namespace mcla::gpu::xess {

backend::vulkan::CreationCallbacks BeginVulkanRequirements(bool requested);
bool RetryVulkanWithoutXeSS();
bool VulkanRequirementsEnabled(VkDevice device);
std::string VulkanRequirementsFailure();

}  // namespace mcla::gpu::xess
