#include "xess_sr_vulkan.h"

#ifdef LARECOMP_XESS_ENABLED
#include <algorithm>
#include <format>
#include <vector>

#include "settings/larecomp_app_settings.h"
#include "xess_api.h"
#include "xess_loader.h"
#include "xess_vulkan_features.h"
#endif

namespace mcla::gpu::xess {

#ifdef LARECOMP_XESS_ENABLED
namespace {

struct Requirements {
  VkInstance instance = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  bool creation_failed = false;
};

Requirements requirements;
bool disabled_after_failure = false;

std::string QueryFailure(const char* name, xess_result_t result) {
  return std::format("XeSS-SR {} returned {}", name, int(result));
}

template <typename Enumerate>
bool AddExtensions(std::vector<const char*>& enabled, const char* const* required,
                   uint32_t count, Enumerate enumerate, std::string& detail) {
  if (!count) return true;
  uint32_t available_count = 0;
  if (enumerate(&available_count, static_cast<VkExtensionProperties*>(nullptr)) != VK_SUCCESS) {
    detail = "XeSS-SR could not enumerate Vulkan extensions";
    return false;
  }
  std::vector<VkExtensionProperties> available(available_count);
  if (enumerate(&available_count, available.data()) != VK_SUCCESS) {
    detail = "XeSS-SR could not read Vulkan extensions";
    return false;
  }
  available.resize(available_count);
  for (uint32_t i = 0; i < count; ++i) {
    const std::string_view name = required[i];
    if (std::ranges::any_of(enabled, [&](const char* ext) { return name == ext; })) continue;
    if (std::ranges::none_of(available, [&](const auto& ext) { return name == ext.extensionName; })) {
      detail = "XeSS-SR requires unavailable extension " + std::string(name);
      return false;
    }
    enabled.push_back(required[i]);
  }
  return true;
}

std::optional<VkResult> Instance(PFN_vkGetInstanceProcAddr next, PFN_vkCreateInstance create,
                                 const VkInstanceCreateInfo* input, const VkAllocationCallbacks* allocator,
                                 VkInstance* instance, std::string& detail) {
  std::lock_guard lock(SrMutex());
  const auto* api = GetSrApi();
  detail = "XeSS-SR runtime: " + StartupStatus()[0].detail;
  if (!api) return {};
  uint32_t count = 0, version = 0;
  const char* const* extensions = nullptr;
  const auto result = api->xessVKGetRequiredInstanceExtensions(&count, &extensions, &version);
  if (result != XESS_RESULT_SUCCESS) {
    detail = QueryFailure("instance requirements", result);
    return {};
  }
  VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  if (input->pApplicationInfo) application = *input->pApplicationInfo;
  if (version > application.apiVersion) {
    const auto api_version = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        next(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
    uint32_t supported = VK_API_VERSION_1_0;
    if (!api_version || api_version(&supported) != VK_SUCCESS || version > supported) {
      detail = "XeSS-SR requires a newer Vulkan API version";
      return {};
    }
    application.apiVersion = version;
  }
  const auto enumerate = reinterpret_cast<PFN_vkEnumerateInstanceExtensionProperties>(
      next(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
  std::vector<const char*> enabled(input->ppEnabledExtensionNames,
                                 input->ppEnabledExtensionNames + input->enabledExtensionCount);
  if (!enumerate || !AddExtensions(enabled, extensions, count, [&](auto* size, auto* data) {
        return enumerate(nullptr, size, data);
      }, detail)) return {};
  auto info = *input;
  info.pApplicationInfo = &application;
  info.enabledExtensionCount = uint32_t(enabled.size());
  info.ppEnabledExtensionNames = enabled.data();
  detail = std::format("XeSS-SR verified {} instance extensions, Vulkan {}.{}", count,
                       VK_API_VERSION_MAJOR(application.apiVersion), VK_API_VERSION_MINOR(application.apiVersion));
  const auto created = create(&info, allocator, instance);
  requirements.creation_failed = created != VK_SUCCESS;
  if (!requirements.creation_failed) requirements.instance = *instance;
  return created;
}

std::optional<VkResult> Device(PFN_vkGetInstanceProcAddr next, PFN_vkCreateDevice create,
                               VkInstance instance, VkPhysicalDevice physical, const VkDeviceCreateInfo* input,
                               const VkAllocationCallbacks* allocator, VkDevice* device, std::string& detail) {
  if (!requirements.instance || instance != requirements.instance) {
    detail = "XeSS-SR instance requirements were unavailable";
    return {};
  }
  std::lock_guard lock(SrMutex());
  const auto& api = *GetSrApi();
  uint32_t count = 0;
  const char* const* extensions = nullptr;
  auto result = api.xessVKGetRequiredDeviceExtensions(instance, physical, &count, &extensions);
  if (result != XESS_RESULT_SUCCESS) {
    detail = QueryFailure("device extensions", result);
    return {};
  }
  const auto enumerate = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
      next(instance, "vkEnumerateDeviceExtensionProperties"));
  std::vector<const char*> enabled(input->ppEnabledExtensionNames,
                                 input->ppEnabledExtensionNames + input->enabledExtensionCount);
  if (!enumerate || !AddExtensions(enabled, extensions, count, [&](auto* size, auto* data) {
        return enumerate(physical, nullptr, size, data);
      }, detail)) return {};

  VulkanFeatures original;
  if (!original.Copy(input->pNext)) {
    detail = std::format("XeSS-SR cannot copy original Vulkan feature type {}", int(original.refused_type));
    return {};
  }
  if (input->pEnabledFeatures) original.core.features = *input->pEnabledFeatures;
  void* patched = &original.core;
  result = api.xessVKGetRequiredDeviceFeatures(instance, physical, &patched);
  if (result != XESS_RESULT_SUCCESS) {
    detail = QueryFailure("device features", result);
    return {};
  }
  VulkanFeatures forwarded;
  if (!forwarded.Copy(patched)) {
    detail = std::format("XeSS-SR returned an unsupported or duplicate Vulkan feature type {}",
                         int(forwarded.refused_type));
    return {};
  }
  if (!forwarded.has_core) {
    detail = "XeSS-SR returned a feature chain without the game's core features";
    return {};
  }
  auto info = *input;
  info.pNext = &forwarded.core;
  info.pEnabledFeatures = nullptr;
  info.enabledExtensionCount = uint32_t(enabled.size());
  info.ppEnabledExtensionNames = enabled.data();
  detail = std::format("XeSS-SR verified {} device extensions and merged its features", count);
  const auto created = create(physical, &info, allocator, device);
  requirements.creation_failed = created != VK_SUCCESS;
  if (!requirements.creation_failed) requirements.device = *device;
  return created;
}

}  // namespace

backend::vulkan::CreationCallbacks BeginVulkanRequirements() {
  requirements = {};
  if (disabled_after_failure || !larecomp::settings::debug_menu.Get() ||
      !larecomp::settings::mcla_test_xess_sr.Get()) return {};
  return {Instance, Device};
}

bool RetryVulkanWithoutXeSS() {
  if (!requirements.creation_failed) return false;
  disabled_after_failure = true;
  return true;
}

bool VulkanRequirementsEnabled(VkDevice device) { return device && device == requirements.device; }
#else
backend::vulkan::CreationCallbacks BeginVulkanRequirements() { return {}; }
bool RetryVulkanWithoutXeSS() { return false; }
bool VulkanRequirementsEnabled(VkDevice) { return false; }
#endif

}  // namespace mcla::gpu::xess
