#include "vulkan_creation_loader.h"
#include "xess_vulkan_features.h"

#include <cstdio>

struct VkInstance_T {};
struct VkPhysicalDevice_T {};
struct VkDevice_T {};

namespace {

using mcla::gpu::backend::vulkan::CreationLoader;

VkInstance_T instances[2];
VkPhysicalDevice_T adapters[2];
VkDevice_T device_handle;
VkAllocationCallbacks allocator{};
VkInstance instance_output;
VkDevice device_output;
VkApplicationInfo application{};
VkInstanceCreateInfo instance_info{};
VkDeviceQueueCreateInfo queue{};
VkPhysicalDeviceFeatures core{};
VkPhysicalDeviceShaderFloat16Int8Features float16{};
VkDeviceCreateInfo device_info{};
const char* instance_extension = "VK_KHR_surface";
const char* device_extension = "VK_KHR_swapchain";
int failures = 0, instances_created = 0, devices_created = 0, reports = 0;
bool layered = false, requested = false;
VkInstance lookup_instance;
VkPhysicalDevice selected;
VkResult device_result;

void Check(bool condition, const char* rule) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", rule);
    ++failures;
  }
}

VKAPI_ATTR VkResult VKAPI_CALL FinalInstance(const VkInstanceCreateInfo* info,
                                             const VkAllocationCallbacks* alloc, VkInstance* output) {
  ++instances_created;
  Check(alloc == &allocator && output == &instance_output, "instance allocator and output");
  if (layered) {
    Check(info != &instance_info && info->pApplicationInfo != &application &&
              info->pApplicationInfo->apiVersion == VK_API_VERSION_1_3,
          "local instance API requirement");
    Check(info->enabledExtensionCount == 3 && info->ppEnabledExtensionNames[0] == instance_extension &&
              std::string_view(info->ppEnabledExtensionNames[1]) == "game instance" &&
              std::string_view(info->ppEnabledExtensionNames[2]) == "layer instance",
          "both layers preserve and extend instance extensions");
  } else {
    Check(info == &instance_info, "declining forwards the original instance info");
  }
  *output = &instances[layered];
  return layered ? VK_SUCCESS : VK_ERROR_EXTENSION_NOT_PRESENT;
}

VKAPI_ATTR VkResult VKAPI_CALL FinalDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                           const VkAllocationCallbacks* alloc, VkDevice* output) {
  ++devices_created;
  Check(physical == selected, "selected adapter at final create");
  Check(alloc == &allocator && output == &device_output, "device allocator and output");
  if (requested) {
    Check(info != &device_info && !info->pEnabledFeatures && info->pNext &&
              static_cast<const VkBaseInStructure*>(info->pNext)->sType ==
                  VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
          "one Features2 replaces pEnabledFeatures");
    if (info->pNext && static_cast<const VkBaseInStructure*>(info->pNext)->sType ==
                           VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) {
      const auto& features = *static_cast<const VkPhysicalDeviceFeatures2*>(info->pNext);
      const auto* other = static_cast<const VkPhysicalDeviceShaderFloat16Int8Features*>(features.pNext);
      Check(features.features.robustBufferAccess && other && other != &float16 &&
                other->sType == float16.sType && other->shaderFloat16 && other->shaderInt8 &&
                !other->pNext,
            "local feature chain preserves original and interposer bits");
    }
    Check(info->enabledExtensionCount == 3 && info->ppEnabledExtensionNames[0] == device_extension &&
              std::string_view(info->ppEnabledExtensionNames[1]) == "game device" &&
              std::string_view(info->ppEnabledExtensionNames[2]) == "layer device",
          "both layers preserve and extend device extensions");
    Check(info->queueCreateInfoCount == 2 &&
              info->pQueueCreateInfos[0].queueFamilyIndex == queue.queueFamilyIndex &&
              info->pQueueCreateInfos[0].pQueuePriorities == queue.pQueuePriorities &&
              info->pQueueCreateInfos[1].queueFamilyIndex == 7,
          "original queues plus the interposer queue");
  } else {
    Check(info == &device_info, "declining forwards the original device info");
  }
  *output = &device_handle;
  return device_result;
}

VKAPI_ATTR VkResult VKAPI_CALL LayerInstance(const VkInstanceCreateInfo* info,
                                             const VkAllocationCallbacks* alloc, VkInstance* output) {
  Check(info->enabledExtensionCount == 2, "game instance extensions reach the interposer");
  if (info->enabledExtensionCount != 2) return VK_ERROR_INITIALIZATION_FAILED;
  const char* extensions[] = {info->ppEnabledExtensionNames[0], info->ppEnabledExtensionNames[1],
                              "layer instance"};
  auto copy = *info;
  copy.enabledExtensionCount = 3;
  copy.ppEnabledExtensionNames = extensions;
  return FinalInstance(&copy, alloc, output);
}

VKAPI_ATTR VkResult VKAPI_CALL LayerDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                           const VkAllocationCallbacks* alloc, VkDevice* output) {
  if (info == &device_info) return FinalDevice(physical, info, alloc, output);
  Check(info->enabledExtensionCount == 2 && info->queueCreateInfoCount == 1 && info->pNext &&
            !info->pEnabledFeatures, "game device request reaches the interposer");
  if (info->enabledExtensionCount != 2 || !info->pNext) return VK_ERROR_INITIALIZATION_FAILED;
  auto* features = const_cast<VkPhysicalDeviceFeatures2*>(
      static_cast<const VkPhysicalDeviceFeatures2*>(info->pNext));
  if (features->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 || !features->pNext) {
    return VK_ERROR_INITIALIZATION_FAILED;
  }
  static_cast<VkPhysicalDeviceShaderFloat16Int8Features*>(features->pNext)->shaderInt8 = VK_TRUE;
  const char* extensions[] = {info->ppEnabledExtensionNames[0], info->ppEnabledExtensionNames[1],
                              "layer device"};
  VkDeviceQueueCreateInfo queues[] = {info->pQueueCreateInfos[0], queue};
  queues[1].queueFamilyIndex = 7;
  auto copy = *info;
  copy.enabledExtensionCount = 3;
  copy.ppEnabledExtensionNames = extensions;
  copy.queueCreateInfoCount = 2;
  copy.pQueueCreateInfos = queues;
  return FinalDevice(physical, &copy, alloc, output);
}

VKAPI_ATTR VkResult VKAPI_CALL ApiVersion(uint32_t* version) {
  *version = VK_API_VERSION_1_3;
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL Features(VkPhysicalDevice physical, VkPhysicalDeviceFeatures* features) {
  features->robustBufferAccess = physical == &adapters[1];
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL DeviceProc(VkDevice, const char*) { return nullptr; }

template <bool Layer>
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL Next(VkInstance instance, const char* name) {
  lookup_instance = instance;
  const std::string_view symbol(name);
  if (symbol == "vkCreateInstance" && !instance) {
    return reinterpret_cast<PFN_vkVoidFunction>(Layer ? LayerInstance : FinalInstance);
  }
  if (symbol == "vkCreateDevice" && instance == &instances[Layer]) {
    return reinterpret_cast<PFN_vkVoidFunction>(Layer ? LayerDevice : FinalDevice);
  }
  if (Layer && symbol == "vkCreateInstance" && instance == &instances[1]) {
    return reinterpret_cast<PFN_vkVoidFunction>(LayerInstance);
  }
  if (Layer && symbol == "vkCreateDevice" && !instance) {
    return reinterpret_cast<PFN_vkVoidFunction>(LayerDevice);
  }
  if (Layer && symbol == "vkEnumerateInstanceVersion" && !instance) {
    return reinterpret_cast<PFN_vkVoidFunction>(ApiVersion);
  }
  if (symbol == "vkGetPhysicalDeviceFeatures" && instance == &instances[Layer]) {
    return reinterpret_cast<PFN_vkVoidFunction>(Features);
  }
  if (symbol == "vkGetDeviceProcAddr") return reinterpret_cast<PFN_vkVoidFunction>(DeviceProc);
  return nullptr;
}

std::optional<VkResult> AddInstance(PFN_vkGetInstanceProcAddr next, PFN_vkCreateInstance create,
                                    const VkInstanceCreateInfo* info, const VkAllocationCallbacks* alloc,
                                    VkInstance* output, std::string& detail) {
  auto version = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
      next(VK_NULL_HANDLE, "vkEnumerateInstanceVersion"));
  uint32_t supported = 0;
  if (!version || version(&supported) != VK_SUCCESS || supported < VK_API_VERSION_1_3) {
    detail = "unsupported API";
    return std::nullopt;
  }
  detail = "API and extension";
  auto app = *info->pApplicationInfo;
  app.apiVersion = VK_API_VERSION_1_3;
  auto copy = *info;
  const char* extensions[] = {info->ppEnabledExtensionNames[0], "game instance"};
  copy.pApplicationInfo = &app;
  copy.enabledExtensionCount = 2;
  copy.ppEnabledExtensionNames = extensions;
  return create(&copy, alloc, output);
}

std::optional<VkResult> AddDevice(PFN_vkGetInstanceProcAddr next, PFN_vkCreateDevice create,
                                  VkInstance parent, VkPhysicalDevice physical,
                                  const VkDeviceCreateInfo* info, const VkAllocationCallbacks* alloc,
                                  VkDevice* output, std::string& detail) {
  Check(parent == &instances[layered] && physical == selected, "lookup parent and selected adapter");
  auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(next(parent, "vkGetPhysicalDeviceFeatures"));
  VkPhysicalDeviceFeatures supported{};
  if (query) query(physical, &supported);
  if (!supported.robustBufferAccess) {
    detail = "unsupported adapter";
    return std::nullopt;
  }
  detail = "extension and Features2";
  auto other = *static_cast<const VkPhysicalDeviceShaderFloat16Int8Features*>(info->pNext);
  VkPhysicalDeviceFeatures2 features{};
  features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  features.features = *info->pEnabledFeatures;
  features.pNext = &other;
  auto copy = *info;
  const char* extensions[] = {info->ppEnabledExtensionNames[0], "game device"};
  copy.pNext = &features;
  copy.pEnabledFeatures = nullptr;
  copy.enabledExtensionCount = 2;
  copy.ppEnabledExtensionNames = extensions;
  return create(physical, &copy, alloc, output);
}

void Report(const char* operation, const char* loader, std::string_view detail, VkResult result) {
  ++reports;
  Check(std::string_view(loader) == (layered ? "interposer" : "system"), "report next loader");
  if (std::string_view(operation) == "vkCreateInstance") {
    Check(detail == (layered ? "API and extension" : "unsupported API") &&
              result == (layered ? VK_SUCCESS : VK_ERROR_EXTENSION_NOT_PRESENT),
          "report instance outcome");
  } else {
    Check(std::string_view(operation) == "vkCreateDevice" &&
              detail == (requested ? "extension and Features2" : "unsupported adapter") &&
              result == device_result, "report device outcome");
  }
}

void TryInstance(PFN_vkGetInstanceProcAddr get_proc, VkResult expected) {
  auto create = reinterpret_cast<PFN_vkCreateInstance>(get_proc(VK_NULL_HANDLE, "vkCreateInstance"));
  Check(create && create != FinalInstance && create != LayerInstance, "wrap the global create lookup");
  const auto result = create ? create(&instance_info, &allocator, &instance_output) : VK_NOT_READY;
  Check(result == expected && instance_output == &instances[layered], "return instance result and output");
}

void TryDevice(PFN_vkGetInstanceProcAddr get_proc, int adapter, VkResult expected) {
  selected = &adapters[adapter];
  requested = adapter == 1;
  device_result = expected;
  const auto instance = &instances[layered];
  const auto create = reinterpret_cast<PFN_vkCreateDevice>(get_proc(instance, "vkCreateDevice"));
  Check(create && create != FinalDevice && create != LayerDevice, "wrap the live device lookup");
  const auto global = layered ? reinterpret_cast<PFN_vkVoidFunction>(LayerDevice) : nullptr;
  Check(get_proc(VK_NULL_HANDLE, "vkCreateDevice") == global &&
            !get_proc(&instances[!layered], "vkCreateDevice") && !get_proc(instance, "vkMissing"),
        "unavailable lookups stay null and preserve the valid binding");
  Check(get_proc(instance, "vkGetDeviceProcAddr") == reinterpret_cast<PFN_vkVoidFunction>(DeviceProc) &&
            lookup_instance == instance, "forward other lookups with their original instance");
  const auto result = create ? create(selected, &device_info, &allocator, &device_output) : VK_NOT_READY;
  Check(result == expected && device_output == &device_handle, "return device result and output");
}

void CheckXeSSFeatureCopies() {
  using mcla::gpu::xess::VulkanFeatures;
  VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT sdk{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT, nullptr, VK_TRUE};
  VkPhysicalDeviceShaderFloat16Int8Features plume{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES, &sdk, VK_TRUE, VK_FALSE};
  VulkanFeatures writable;
  Check(writable.Copy(&plume), "copy the Plume and SDK feature nodes");
  auto* copy = static_cast<VkPhysicalDeviceShaderFloat16Int8Features*>(writable.core.pNext);
  auto* tail = copy ? static_cast<VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT*>(copy->pNext) : nullptr;
  Check(copy && copy != &plume && copy->shaderFloat16 && tail && tail != &sdk &&
            tail->mutableDescriptorType && !tail->pNext, "preserve feature values in independent nodes");
  if (copy && tail) {
    copy->shaderInt8 = VK_TRUE;
    tail->mutableDescriptorType = VK_FALSE;
  }
  Check(!plume.shaderInt8 && sdk.mutableDescriptorType, "a downstream layer cannot patch the original nodes");
  VkPhysicalDeviceFeatures2 core_copy{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &plume};
  core_copy.features.robustBufferAccess = VK_TRUE;
  VkPhysicalDeviceVulkan12Features aggregate{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &core_copy};
  aggregate.shaderInt8 = VK_TRUE;
  VulkanFeatures merged;
  Check(merged.Copy(&aggregate) && merged.has_core && merged.core.features.robustBufferAccess,
        "retain core features when the SDK prepends a feature node");
  const auto* first = static_cast<const VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT*>(merged.core.pNext);
  const auto* promoted = first && first->sType == sdk.sType
      ? static_cast<const VkPhysicalDeviceVulkan12Features*>(first->pNext) : nullptr;
  Check(promoted && promoted != &aggregate && promoted->sType == aggregate.sType &&
            promoted->shaderFloat16 && promoted->shaderInt8 && !promoted->pNext,
        "merge promoted feature bits without forwarding the overlapping node");
  auto duplicate = plume;
  duplicate.pNext = &plume;
  VulkanFeatures duplicated;
  Check(!duplicated.Copy(&duplicate), "decline duplicate feature types");
  VkBaseInStructure unknown{VK_STRUCTURE_TYPE_MAX_ENUM, nullptr};
  VulkanFeatures unrecognized;
  Check(!unrecognized.Copy(&unknown), "decline a feature whose structure cannot be copied");
}

}  // namespace

int main() {
  CheckXeSSFeatureCopies();
  application.apiVersion = VK_API_VERSION_1_2;
  instance_info.pApplicationInfo = &application;
  instance_info.enabledExtensionCount = 1;
  instance_info.ppEnabledExtensionNames = &instance_extension;
  const float priority = 1.0f;
  queue.queueFamilyIndex = 3;
  queue.queueCount = 1;
  queue.pQueuePriorities = &priority;
  core.robustBufferAccess = VK_TRUE;
  float16.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES;
  float16.shaderFloat16 = VK_TRUE;
  device_info.pNext = &float16;
  device_info.pEnabledFeatures = &core;
  device_info.queueCreateInfoCount = 1;
  device_info.pQueueCreateInfos = &queue;
  device_info.enabledExtensionCount = 1;
  device_info.ppEnabledExtensionNames = &device_extension;

  Check(CreationLoader::Begin(Next<false>, {}, "system") == Next<false>, "empty callbacks bypass composition");
  Check(!CreationLoader::Begin(nullptr, {AddInstance, AddDevice}, "system"), "no downstream loader");
  const auto device_only = CreationLoader::Begin(Next<false>, {nullptr, AddDevice}, "system");
  Check(!device_only(&instances[0], "vkCreateInstance"), "do not hide a missing instance create");
  TryInstance(device_only, VK_ERROR_EXTENSION_NOT_PRESENT);
  const auto instance_only = CreationLoader::Begin(Next<false>, {AddInstance, nullptr}, "system");
  TryDevice(instance_only, 0, VK_ERROR_FEATURE_NOT_PRESENT);
  const auto system = CreationLoader::Begin(Next<false>, {AddInstance, AddDevice}, "system", Report);
  TryInstance(system, VK_ERROR_EXTENSION_NOT_PRESENT);
  TryDevice(system, 0, VK_ERROR_FEATURE_NOT_PRESENT);

  layered = true;
  const auto interposer = CreationLoader::Begin(Next<true>, {AddInstance, AddDevice}, "interposer", Report);
  TryInstance(interposer, VK_SUCCESS);
  Check(interposer(&instances[1], "vkCreateInstance") == reinterpret_cast<PFN_vkVoidFunction>(LayerInstance),
        "forward a live-instance create-instance lookup unchanged");
  TryDevice(interposer, 1, VK_SUCCESS);
  TryDevice(interposer, 0, VK_ERROR_DEVICE_LOST);
  Check(instances_created == 3 && devices_created == 4 && reports == 5, "one call and report per attempt");
  Check(application.apiVersion == VK_API_VERSION_1_2 && instance_info.enabledExtensionCount == 1 &&
            device_info.pNext == &float16 && device_info.pEnabledFeatures == &core &&
            !float16.shaderInt8 && queue.queueFamilyIndex == 3, "Plume inputs survive both layers");
  std::printf("Vulkan creation loader: %d failure(s)\n", failures);
  return failures != 0;
}
