// MCLA GPU renderer -- the Vulkan half of the FidelityFX backend. See temporal_ffx_glue.h.

#include <new>

#include <vk/ffx_api_vk.h>

#include "temporal_ffx_glue.h"

#ifdef _WIN32
#include "ffx_vk_pool.h"
#else
#include <cstdlib>
#include <rex/logging/log_category.h>
#endif

namespace mcla::gpu::ffx_glue::vulkan {

bool FillBackendDesc(const backend::NativeDevice& device, BackendDesc* out) {
  static_assert(sizeof(ffxCreateBackendVKDesc) <= sizeof(BackendDesc::storage));
  if (!device.device || !device.physical_device || !device.get_device_proc_addr) {
    return false;
  }
#ifndef _WIN32
  // The library's switches (cmake/fidelityfx/ffx_memory_types.h), so that a log says which were on.
  for (const char* name : {"LARECOMP_FFX_MEMORY", "LARECOMP_FFX_DCC", "LARECOMP_FFX_SYNC", "LARECOMP_FFX_POOL"}) {
    if (const char* value = std::getenv(name)) {
      REXLOG_INFO("[gpu] FidelityFX switch {}={}", name, value);
    }
  }
#endif
  auto* desc = new (out->storage) ffxCreateBackendVKDesc{};
  desc->header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
  desc->deviceContext.vkDevice = reinterpret_cast<VkDevice>(device.device);
  desc->deviceContext.vkPhysicalDevice = reinterpret_cast<VkPhysicalDevice>(device.physical_device);
#ifdef _WIN32
  // The runtime's descriptor pool is made smaller on its way to the driver (ffx_vk_pool.h).
  desc->deviceContext.vkDeviceProcAddr = ffx_vk_pool::Wrap(
      reinterpret_cast<PFN_vkGetDeviceProcAddr>(device.get_device_proc_addr));
#else
  // Linux keeps the pool the backend asks for: nobody has seen the smaller one draw on a Radeon there.
  desc->deviceContext.vkDeviceProcAddr =
      reinterpret_cast<PFN_vkGetDeviceProcAddr>(device.get_device_proc_addr);
#endif
  out->header = &desc->header;
  out->query_device = &desc->deviceContext;
  return true;
}

}  // namespace mcla::gpu::ffx_glue::vulkan
