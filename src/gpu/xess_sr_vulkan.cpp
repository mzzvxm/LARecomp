#include "xess_sr_vulkan.h"

#ifdef LARECOMP_XESS_ENABLED
#include <algorithm>
#include <format>
#include <utility>
#include <vector>

#include "xess_api.h"
#include "xess_loader.h"
#include "vulkan_xess_features.h"
#endif

namespace mcla::gpu::xess {

#ifdef LARECOMP_XESS_ENABLED
namespace {

struct Requirements {
  VkInstance instance = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  std::string refusal;
  bool creation_failed = false;
};

Requirements requirements;
bool disabled_after_failure = false;

std::string QueryFailure(const char* name, xess_result_t result) {
  return std::format("XeSS-SR {} returned {}", name, int(result));
}

std::optional<VkResult> Decline(std::string& detail, std::string reason) {
  requirements.refusal = reason;
  detail = std::move(reason);
  return {};
}

bool CreateFailed(VkResult result, const char* operation) {
  if (result == VK_SUCCESS) return false;
  requirements.refusal = std::format("XeSS-SR Vulkan {} returned {}", operation, int(result));
  requirements.creation_failed = true;
  return true;
}

template <typename Enumerate>
std::string AddExtensions(std::vector<const char*>& enabled, const char* const* required,
                          uint32_t count, Enumerate enumerate) {
  if (!count) return {};
  uint32_t available_count = 0;
  if (enumerate(&available_count, static_cast<VkExtensionProperties*>(nullptr)) != VK_SUCCESS) {
    return "XeSS-SR could not enumerate Vulkan extensions";
  }
  std::vector<VkExtensionProperties> available(available_count);
  if (enumerate(&available_count, available.data()) != VK_SUCCESS) {
    return "XeSS-SR could not read Vulkan extensions";
  }
  available.resize(available_count);
  for (uint32_t i = 0; i < count; ++i) {
    const std::string_view name = required[i];
    if (std::ranges::any_of(enabled, [&](const char* ext) { return name == ext; })) continue;
    if (std::ranges::none_of(available, [&](const auto& ext) { return name == ext.extensionName; })) {
      return "XeSS-SR requires unavailable extension " + std::string(name);
    }
    enabled.push_back(required[i]);
  }
  return {};
}

std::optional<VkResult> Instance(PFN_vkGetInstanceProcAddr next, PFN_vkCreateInstance create,
                                 const VkInstanceCreateInfo* input, const VkAllocationCallbacks* allocator,
                                 VkInstance* instance, std::string& detail) {
  std::lock_guard lock(SrMutex());
  const auto* api = GetSrApi();
  if (!api) return Decline(detail, "XeSS-SR runtime: " + StartupStatus()[0].detail);
  uint32_t count = 0, version = 0;
  const char* const* extensions = nullptr;
  const auto result = api->xessVKGetRequiredInstanceExtensions(&count, &extensions, &version);
  if (result != XESS_RESULT_SUCCESS) {
    return Decline(detail, QueryFailure("instance requirements", result));
  }
  VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  if (input->pApplicationInfo) application = *input->pApplicationInfo;
  if (version > application.apiVersion) {
    const auto api_version = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        next(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
    uint32_t supported = VK_API_VERSION_1_0;
    if (!api_version || api_version(&supported) != VK_SUCCESS || version > supported) {
      return Decline(detail, "XeSS-SR requires a newer Vulkan API version");
    }
    application.apiVersion = version;
  }
  const auto enumerate = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
      next(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
  std::vector<const char*> enabled(input->ppEnabledExtensionNames,
                                 input->ppEnabledExtensionNames + input->enabledExtensionCount);
  if (!enumerate) return Decline(detail, "XeSS-SR could not find Vulkan instance extension enumeration");
  if (auto failure = AddExtensions(enabled, extensions, count, [&](auto* size, auto* data) {
        return enumerate(nullptr, size, data);
      }); !failure.empty()) return Decline(detail, std::move(failure));
  auto info = *input;
  info.pApplicationInfo = &application;
  info.enabledExtensionCount = uint32_t(enabled.size());
  info.ppEnabledExtensionNames = enabled.data();
  detail = std::format("XeSS-SR verified {} instance extensions, Vulkan {}.{}", count,
                       VK_API_VERSION_MAJOR(application.apiVersion), VK_API_VERSION_MINOR(application.apiVersion));
  const auto created = create(&info, allocator, instance);
  if (!CreateFailed(created, "vkCreateInstance")) requirements.instance = *instance;
  return created;
}

std::optional<VkResult> Device(PFN_vkGetInstanceProcAddr next, PFN_vkCreateDevice create,
                               VkInstance instance, VkPhysicalDevice physical, const VkDeviceCreateInfo* input,
                               const VkAllocationCallbacks* allocator, VkDevice* device, std::string& detail) {
  if (!requirements.instance || instance != requirements.instance) {
    detail = VulkanRequirementsFailure();
    return {};
  }
  std::lock_guard lock(SrMutex());
  const auto& api = *GetSrApi();
  uint32_t count = 0;
  const char* const* extensions = nullptr;
  auto result = api.xessVKGetRequiredDeviceExtensions(instance, physical, &count, &extensions);
  if (result != XESS_RESULT_SUCCESS) {
    return Decline(detail, QueryFailure("device extensions", result));
  }
  const auto enumerate = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
      next(instance, "vkEnumerateDeviceExtensionProperties"));
  std::vector<const char*> enabled(input->ppEnabledExtensionNames,
                                 input->ppEnabledExtensionNames + input->enabledExtensionCount);
  if (!enumerate) return Decline(detail, "XeSS-SR could not find Vulkan device extension enumeration");
  if (auto failure = AddExtensions(enabled, extensions, count, [&](auto* size, auto* data) {
        return enumerate(physical, nullptr, size, data);
      }); !failure.empty()) return Decline(detail, std::move(failure));

  VulkanFeatures original;
  if (!original.Copy(input->pNext)) {
    return Decline(detail, std::format("XeSS-SR cannot copy original Vulkan feature type {}",
                                       int(original.refused_type)));
  }
  if (input->pEnabledFeatures) original.core.features = *input->pEnabledFeatures;
  void* patched = &original.core;
  result = api.xessVKGetRequiredDeviceFeatures(instance, physical, &patched);
  if (result != XESS_RESULT_SUCCESS) {
    return Decline(detail, QueryFailure("device features", result));
  }
  VulkanFeatures forwarded;
  if (!forwarded.Copy(patched)) {
    return Decline(detail, std::format("XeSS-SR returned an unsupported or duplicate Vulkan feature type {}",
                                       int(forwarded.refused_type)));
  }
  if (!forwarded.has_core) {
    return Decline(detail, "XeSS-SR returned a feature chain without the game's core features");
  }
  auto info = *input;
  info.pNext = &forwarded.core;
  info.pEnabledFeatures = nullptr;
  info.enabledExtensionCount = uint32_t(enabled.size());
  info.ppEnabledExtensionNames = enabled.data();
  detail = std::format("XeSS-SR verified {} device extensions and merged its features", count);
  const auto created = create(physical, &info, allocator, device);
  if (!CreateFailed(created, "vkCreateDevice")) requirements.device = *device;
  return created;
}

}  // namespace

backend::vulkan::CreationCallbacks BeginVulkanRequirements(bool requested) {
  if (disabled_after_failure) return {};
  requirements = {};
  return requested ? backend::vulkan::CreationCallbacks{Instance, Device}
                   : backend::vulkan::CreationCallbacks{};
}

bool RetryVulkanWithoutXeSS() {
  if (!requirements.creation_failed) return false;
  requirements.creation_failed = false;
  disabled_after_failure = true;
  return true;
}

bool VulkanRequirementsEnabled(VkDevice device) { return device && device == requirements.device; }

std::string VulkanRequirementsFailure() {
  return requirements.refusal.empty() ? "the Vulkan device was created without the XeSS requirements"
                                      : requirements.refusal;
}
#else
backend::vulkan::CreationCallbacks BeginVulkanRequirements(bool) { return {}; }
bool RetryVulkanWithoutXeSS() { return false; }
bool VulkanRequirementsEnabled(VkDevice) { return false; }
std::string VulkanRequirementsFailure() { return "this build does not include XeSS-SR"; }
#endif

}  // namespace mcla::gpu::xess
