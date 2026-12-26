#pragma once
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <vulkan/vulkan.h>

// Switches for finding a fault on a player's PC, set in the environment. With none set, the backend
// behaves as the SDK wrote it.
//   LARECOMP_FFX_MEMORY=cached   AMD's resources stay out of the uncached memory types, and its images
//                                are asked to be uncompressed where the driver offers that
//   LARECOMP_FFX_DCC=on|off      colour compression of AMD's images, whatever the memory
//   LARECOMP_FFX_SYNC=full       a full barrier before each of AMD's GPU jobs
//   LARECOMP_FFX_POOL=small      a descriptor pool sized by what a set can bind
inline bool FfxLinuxSwitch(const char* name, const char* value) {
    const char* set = std::getenv(name);
    return set && std::strcmp(set, value) == 0;
}

struct FfxLinuxImagePolicy {
    bool cached;   // leave the uncached memory types out
    bool dcc_off;  // ask the driver not to compress AMD's images
};

// Cached memory without the request for uncompressed images gave a Radeon player noise for a picture,
// and no Radeon has confirmed the pair, so both wait for the switch.
inline FfxLinuxImagePolicy FfxLinuxPolicy(VkPhysicalDevice device,
                                          PFN_vkGetPhysicalDeviceProperties properties,
                                          PFN_vkEnumerateDeviceExtensionProperties extensions) {
    FfxLinuxImagePolicy policy{FfxLinuxSwitch("LARECOMP_FFX_MEMORY", "cached"), false};
    const bool off = FfxLinuxSwitch("LARECOMP_FFX_DCC", "off");
    if (!(off || (policy.cached && !FfxLinuxSwitch("LARECOMP_FFX_DCC", "on")))) {
        return policy;
    }
    VkPhysicalDeviceProperties found{};
    properties(device, &found);
    if (found.vendorID != 0x1002) {
        return policy;
    }
    uint32_t count = 0;
    extensions(device, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> list(count);
    extensions(device, nullptr, &count, list.data());
    for (uint32_t i = 0; i < count; ++i) {
        policy.dcc_off |= std::strcmp(list[i].extensionName, VK_EXT_IMAGE_COMPRESSION_CONTROL_EXTENSION_NAME) == 0;
    }
    return policy;
}

// The switch for a full barrier: everything written so far is made visible to everything after.
inline void FfxLinuxFullBarrier(PFN_vkCmdPipelineBarrier barrier, VkCommandBuffer list) {
    static const bool on = FfxLinuxSwitch("LARECOMP_FFX_SYNC", "full");
    if (!on) {
        return;
    }
    const VkMemoryBarrier all{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_MEMORY_WRITE_BIT,
                              VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    barrier(list, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &all,
            0, nullptr, 0, nullptr);
}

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
