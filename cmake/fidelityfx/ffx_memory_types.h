#pragma once
#include <cstdint>
#include <vulkan/vulkan.h>

// Which of the allowed memory types AMD's Vulkan backend may pick from. Its search keeps the last
// match, and RADV lists uncached copies of its memory types after the cached ones: every image would
// bypass the GPU's caches. Leave those out, unless nothing else matches the request.
inline uint32_t FfxLinuxCachedMemoryTypes(const VkPhysicalDeviceMemoryProperties& memory,
                                          uint32_t allowed, VkMemoryPropertyFlags requested) {
    constexpr VkMemoryPropertyFlags kUncached =
        VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD | VK_MEMORY_PROPERTY_DEVICE_UNCACHED_BIT_AMD;
    uint32_t cached = 0;
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i) {
        const VkMemoryPropertyFlags flags = memory.memoryTypes[i].propertyFlags;
        if ((allowed & (1u << i)) && (flags & requested) && !(flags & kUncached)) {
            cached |= 1u << i;
        }
    }
    return cached ? cached : allowed;
}
