#pragma once
// ===========================================================================
// MCLA GPU renderer -- the size of the descriptor pool AMD's Vulkan backend asks for
// ===========================================================================
// The FidelityFX Vulkan backend (ffx_vk.cpp) makes one descriptor pool per backend with 8000 sets for
// each effect context (200 pipelines, 40 sets each) and 512 descriptors of every type for every set:
// the size of its whole resource table, where one set binds a few dozen at most. AMD's Windows driver
// takes memory for the pool as asked: measured, about 1000 MiB for the upscaler's context and 3000
// MiB for frame generation's two, outside what Vulkan's memory budget reports. That does not fit a 4 GB
// card. NVIDIA's driver takes next to nothing for it.
//
// The runtime calls Vulkan through the vkGetDeviceProcAddr we hand it, so the pool it asks for is
// made smaller on the way: 64 descriptors per set of each type, 128 storage buffers. AMD's backend
// asserts that a pipeline binds under 64 textures and under 64 buffers each way (buffers to read and to
// write share the storage buffer type), under 3 constant buffers and at most 16 samplers, so every set
// still fits. The number of sets is unchanged. A pool of any other shape is passed through as it is.
//
// No renderer, no SDK and no GPU: ffx_vk_pool_test.cpp checks it with a made-up driver.
// ===========================================================================

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>

#include <vulkan/vulkan_core.h>

namespace mcla::gpu::ffx_vk_pool {

inline constexpr uint32_t kSetsPerContext = 200 * 40;
inline constexpr uint32_t kAskedPerSet = 512;
inline constexpr uint32_t kGivenPerSet = 64;
inline constexpr uint32_t kMaxRows = 8;

using Rows = std::array<VkDescriptorPoolSize, kMaxRows>;

// True when `info` is the backend's pool: then `rows` holds its smaller sizes.
inline bool Shrink(const VkDescriptorPoolCreateInfo& info, Rows* rows) {
  if (info.pNext || info.maxSets == 0 || info.maxSets % kSetsPerContext != 0 || info.poolSizeCount == 0 ||
      info.poolSizeCount > kMaxRows) {
    return false;
  }
  for (uint32_t i = 0; i < info.poolSizeCount; ++i) {
    const VkDescriptorPoolSize& asked = info.pPoolSizes[i];
    if (asked.descriptorCount != uint64_t(info.maxSets) * kAskedPerSet) {
      return false;
    }
    uint32_t per_set = kGivenPerSet;
    switch (asked.type) {
      case VK_DESCRIPTOR_TYPE_SAMPLER:
      case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
      case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
      case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
        break;
      case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
        per_set = 2 * kGivenPerSet;
        break;
      default:
        return false;
    }
    (*rows)[i] = {asked.type, info.maxSets * per_set};
  }
  return true;
}

// The driver's own functions, kept by GetDeviceProcAddr below. The process has one device.
inline std::atomic<PFN_vkGetDeviceProcAddr> g_get_device_proc_addr{nullptr};
inline std::atomic<PFN_vkCreateDescriptorPool> g_create_descriptor_pool{nullptr};

inline VKAPI_ATTR VkResult VKAPI_CALL CreateDescriptorPool(VkDevice device,
                                                           const VkDescriptorPoolCreateInfo* info,
                                                           const VkAllocationCallbacks* allocator,
                                                           VkDescriptorPool* pool) {
  const PFN_vkCreateDescriptorPool create = g_create_descriptor_pool.load();
  Rows rows;
  if (info && Shrink(*info, &rows)) {
    VkDescriptorPoolCreateInfo smaller = *info;
    smaller.pPoolSizes = rows.data();
    return create(device, &smaller, allocator, pool);
  }
  return create(device, info, allocator, pool);
}

inline VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice device, const char* name) {
  const PFN_vkVoidFunction function = g_get_device_proc_addr.load()(device, name);
  if (function && std::strcmp(name, "vkCreateDescriptorPool") == 0) {
    g_create_descriptor_pool.store(reinterpret_cast<PFN_vkCreateDescriptorPool>(function));
    return reinterpret_cast<PFN_vkVoidFunction>(&CreateDescriptorPool);
  }
  return function;
}

// What the runtime is handed in place of `get`.
inline PFN_vkGetDeviceProcAddr Wrap(PFN_vkGetDeviceProcAddr get) {
  g_get_device_proc_addr.store(get);
  return &GetDeviceProcAddr;
}

}  // namespace mcla::gpu::ffx_vk_pool
