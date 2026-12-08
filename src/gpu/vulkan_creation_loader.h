#pragma once

#include <cstring>
#include <optional>
#include <string>
#include <string_view>

#include <vulkan/vulkan_core.h>

namespace mcla::gpu::backend::vulkan {

struct CreationCallbacks {
  // Forward one synchronous create with caller-owned copies and return its result, or
  // return nullopt without calling create to use the original inputs. Leave a reason or
  // describe the additions in detail. Downstream layers may write to feature structs.
  using Instance = std::optional<VkResult> (*)(PFN_vkGetInstanceProcAddr, PFN_vkCreateInstance,
                                               const VkInstanceCreateInfo*,
                                               const VkAllocationCallbacks*, VkInstance*, std::string&);
  using Device = std::optional<VkResult> (*)(PFN_vkGetInstanceProcAddr, PFN_vkCreateDevice,
                                             VkInstance, VkPhysicalDevice, const VkDeviceCreateInfo*,
                                             const VkAllocationCallbacks*, VkDevice*, std::string&);
  Instance instance = nullptr;
  Device device = nullptr;

  explicit operator bool() const { return instance || device; }
};

// Register on the device creation thread. The registration is reused on later attempts.
void SetCreationCallbacks(CreationCallbacks callbacks);

class CreationLoader {
 public:
  using Report = void (*)(const char* operation, const char* loader, std::string_view detail, VkResult);

  // Plume's Volk dispatch is process-wide. Start only after the previous interface and
  // device are gone. Keep next and its owning module valid until the new ones are gone.
  // The two create lookups write attempt state and belong to the creation thread.
  static PFN_vkGetInstanceProcAddr Begin(PFN_vkGetInstanceProcAddr next, CreationCallbacks callbacks,
                                        const char* loader, Report report = nullptr) {
    attempt_ = {next, callbacks, loader, report};
    return next && callbacks ? &GetInstanceProcAddr : next;
  }

 private:
  struct Attempt {
    PFN_vkGetInstanceProcAddr next;
    CreationCallbacks callbacks;
    const char* loader;
    Report report;
    PFN_vkCreateInstance create_instance = nullptr;
    PFN_vkCreateDevice create_device = nullptr;
    VkInstance parent = VK_NULL_HANDLE;
  };

  static Attempt attempt_;

  static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetInstanceProcAddr(VkInstance instance,
                                                                    const char* name) {
    const auto proc = attempt_.next(instance, name);
    if (!proc) {
      return nullptr;
    }
    if (!instance && std::strcmp(name, "vkCreateInstance") == 0) {
      attempt_.create_instance = reinterpret_cast<PFN_vkCreateInstance>(proc);
      return reinterpret_cast<PFN_vkVoidFunction>(&CreateInstance);
    }
    if (instance && std::strcmp(name, "vkCreateDevice") == 0) {
      attempt_.create_device = reinterpret_cast<PFN_vkCreateDevice>(proc);
      attempt_.parent = instance;
      return reinterpret_cast<PFN_vkVoidFunction>(&CreateDevice);
    }
    return proc;
  }

  static void ReportCreate(const char* operation, bool forwarded, std::string_view detail,
                           VkResult result) {
    if (attempt_.report) {
      attempt_.report(operation, attempt_.loader,
                      detail.empty() ? (forwarded ? "callback forwarded" : "none") : detail, result);
    }
  }

  static VKAPI_ATTR VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo* info,
                                                       const VkAllocationCallbacks* allocator,
                                                       VkInstance* instance) {
    std::string detail;
    std::optional<VkResult> forwarded;
    if (attempt_.callbacks.instance) {
      forwarded = attempt_.callbacks.instance(attempt_.next, attempt_.create_instance, info, allocator,
                                              instance, detail);
    }
    const VkResult result = forwarded ? *forwarded : attempt_.create_instance(info, allocator, instance);
    ReportCreate("vkCreateInstance", forwarded.has_value(), detail, result);
    return result;
  }

  static VKAPI_ATTR VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice physical_device,
                                                     const VkDeviceCreateInfo* info,
                                                     const VkAllocationCallbacks* allocator,
                                                     VkDevice* device) {
    std::string detail;
    std::optional<VkResult> forwarded;
    if (attempt_.callbacks.device) {
      forwarded = attempt_.callbacks.device(attempt_.next, attempt_.create_device, attempt_.parent,
                                            physical_device, info, allocator, device, detail);
    }
    const VkResult result = forwarded ? *forwarded
                                     : attempt_.create_device(physical_device, info, allocator, device);
    ReportCreate("vkCreateDevice", forwarded.has_value(), detail, result);
    return result;
  }
};

inline CreationLoader::Attempt CreationLoader::attempt_{};

}  // namespace mcla::gpu::backend::vulkan
