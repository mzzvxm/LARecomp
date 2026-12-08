#pragma once

#include "vulkan_creation_loader.h"

namespace mcla::gpu::xess {

backend::vulkan::CreationCallbacks BeginVulkanRequirements();
bool RetryVulkanWithoutXeSS();
bool VulkanRequirementsEnabled(VkDevice device);

}  // namespace mcla::gpu::xess
