#include "xess_sr_vulkan.h"

#include <cstdio>
#include <cstring>

#include "xess_api.h"
#include "xess_loader.h"
#include "xess_sr.h"

namespace {

using mcla::gpu::backend::vulkan::CreationLoader;
using namespace mcla::gpu::xess;

int failures = 0;
int handles[3]{};
const auto instance_handle = reinterpret_cast<VkInstance>(&handles[0]);
const auto physical_handle = reinterpret_cast<VkPhysicalDevice>(&handles[1]);
const auto device_handle = reinterpret_cast<VkDevice>(&handles[2]);
constexpr char kBase[] = "VK_KHR_base";
constexpr char kExtra[] = "VK_EXT_extra";
constexpr const char* kRequested[] = {kBase, kExtra, kExtra};
uint32_t supported_version = VK_API_VERSION_1_3;
bool device_extension_available = true;
bool refuse_create = false;
bool expect_instance_requirements = true;
bool expect_device_requirements = true;

void Check(bool condition, const char* message) {
  if (condition) return;
  ++failures;
  std::printf("FAIL: %s\n", message);
}

xess_result_t InstanceRequirements(uint32_t* count, const char* const** names, uint32_t* version) {
  *count = 3;
  *names = kRequested;
  *version = VK_API_VERSION_1_3;
  return XESS_RESULT_SUCCESS;
}

xess_result_t DeviceRequirements(VkInstance instance, VkPhysicalDevice physical,
                                uint32_t* count, const char* const** names) {
  Check(instance == instance_handle && physical == physical_handle, "query the selected Vulkan device");
  *count = 3;
  *names = kRequested;
  return XESS_RESULT_SUCCESS;
}

xess_result_t DeviceFeatures(VkInstance, VkPhysicalDevice, void** chain) {
  auto* core = static_cast<VkPhysicalDeviceFeatures2*>(*chain);
  Check(core->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 && core->features.samplerAnisotropy,
        "convert legacy core bits before asking XeSS for features");
  core->features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
  static VkPhysicalDeviceDescriptorIndexingFeatures indexing{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES};
  indexing.pNext = core;
  indexing.descriptorBindingPartiallyBound = VK_TRUE;
  *chain = &indexing;
  return XESS_RESULT_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL EnumerateVersion(uint32_t* version) {
  *version = supported_version;
  return VK_SUCCESS;
}

VkResult EnumerateExtensions(uint32_t* count, VkExtensionProperties* properties, bool available) {
  *count = available ? 1 : 0;
  if (properties && *count) std::memcpy(properties[0].extensionName, kExtra, sizeof(kExtra));
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL EnumerateInstance(const char*, uint32_t* count, VkExtensionProperties* props) {
  return EnumerateExtensions(count, props, true);
}

VKAPI_ATTR VkResult VKAPI_CALL EnumerateDevice(VkPhysicalDevice, const char*, uint32_t* count,
                                               VkExtensionProperties* props) {
  return EnumerateExtensions(count, props, device_extension_available);
}

void CheckExtensions(uint32_t count, const char* const* names, bool added) {
  Check(count == (added ? 2u : 1u), "the original and SDK extensions appear once");
  Check(count && std::string_view(names[0]) == kBase, "keep the original extension");
  if (added && count >= 2) Check(std::string_view(names[1]) == kExtra, "forward the requested extension");
}

VKAPI_ATTR VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo* info,
                                              const VkAllocationCallbacks*, VkInstance* handle) {
  Check(info->pApplicationInfo->apiVersion == (expect_instance_requirements ? VK_API_VERSION_1_3 : VK_API_VERSION_1_2),
        "raise API version only for a supported request");
  CheckExtensions(info->enabledExtensionCount, info->ppEnabledExtensionNames, expect_instance_requirements);
  *handle = instance_handle;
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                            const VkAllocationCallbacks*, VkDevice* handle) {
  Check(physical == physical_handle, "forward the selected physical device");
  CheckExtensions(info->enabledExtensionCount, info->ppEnabledExtensionNames, expect_device_requirements);
  if (expect_device_requirements) {
    const auto* core = static_cast<const VkPhysicalDeviceFeatures2*>(info->pNext);
    const bool has_core = core && core->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    Check(!info->pEnabledFeatures && has_core && core->features.samplerAnisotropy &&
              core->features.shaderStorageImageWriteWithoutFormat,
          "forward the game and XeSS core features together");
    const auto* features = has_core ? static_cast<const VkPhysicalDeviceVulkan12Features*>(core->pNext) : nullptr;
    Check(features && features->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES &&
              features->timelineSemaphore && features->descriptorBindingPartiallyBound &&
              !features->descriptorIndexing && !features->pNext,
          "merge a descriptor subset without requesting the aggregate descriptor feature");
  } else {
    Check(info->pEnabledFeatures && info->pEnabledFeatures->samplerAnisotropy &&
              static_cast<const VkBaseInStructure*>(info->pNext)->sType ==
                  VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
          "forward the original core and Vulkan 1.2 features after a refusal");
  }
  if (refuse_create) return VK_ERROR_FEATURE_NOT_PRESENT;
  *handle = device_handle;
  return VK_SUCCESS;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetProc(VkInstance, const char* name) {
  const std::string_view proc(name);
  if (proc == "vkCreateInstance") return reinterpret_cast<PFN_vkVoidFunction>(CreateInstance);
  if (proc == "vkEnumerateInstanceVersion") return reinterpret_cast<PFN_vkVoidFunction>(EnumerateVersion);
  if (proc == "vkEnumerateInstanceExtensionProperties") return reinterpret_cast<PFN_vkVoidFunction>(EnumerateInstance);
  if (proc == "vkCreateDevice") return reinterpret_cast<PFN_vkVoidFunction>(CreateDevice);
  if (proc == "vkEnumerateDeviceExtensionProperties") return reinterpret_cast<PFN_vkVoidFunction>(EnumerateDevice);
  return nullptr;
}

void Attempt(bool enable, VkResult expected) {
  const auto loader = CreationLoader::Begin(GetProc, BeginVulkanRequirements(enable), "test");
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_2;
  const char* base = kBase;
  VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  instance_info.pApplicationInfo = &app;
  instance_info.enabledExtensionCount = 1;
  instance_info.ppEnabledExtensionNames = &base;
  VkInstance instance = VK_NULL_HANDLE;
  const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(loader(VK_NULL_HANDLE, "vkCreateInstance"));
  Check(create_instance(&instance_info, nullptr, &instance) == VK_SUCCESS, "create a Vulkan instance");
  Check(app.apiVersion == VK_API_VERSION_1_2, "preserve the original application info");

  VkPhysicalDeviceFeatures core{};
  core.samplerAnisotropy = VK_TRUE;
  VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  v12.timelineSemaphore = VK_TRUE;
  VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  device_info.pNext = &v12;
  device_info.pEnabledFeatures = &core;
  device_info.enabledExtensionCount = 1;
  device_info.ppEnabledExtensionNames = &base;
  VkDevice device = VK_NULL_HANDLE;
  const auto create_device = reinterpret_cast<PFN_vkCreateDevice>(loader(instance, "vkCreateDevice"));
  Check(create_device(physical_handle, &device_info, nullptr, &device) == expected, "forward the device result");
  Check(!core.shaderStorageImageWriteWithoutFormat && !v12.descriptorBindingPartiallyBound,
        "preserve the caller-owned feature structs");
  Check(VulkanRequirementsEnabled(device) == (expected == VK_SUCCESS && expect_device_requirements),
        "mark only an enabled device");
}

struct Inputs {
  VkFormat color, motion, depth, output;
  float jitter[2]{-0.25f, 0.375f};
  uint32_t render_size[2]{768, 432};
  bool reset = false;
};

constexpr auto kParams = mcla::gpu::XeSSVulkanExecuteParams<xess_vk_execute_params_t>(
    Inputs{VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R32_SFLOAT,
           VK_FORMAT_R16G16B16A16_SFLOAT},
    true, [](VkFormat format, bool output) {
      xess_vk_image_view_info view{};
      view.format = format;
      view.width = output ? 1280 : 768;
      view.height = output ? 720 : 432;
      return view;
    });
static_assert(kParams.colorTexture.width == 768 && kParams.outputTexture.width == 1280 &&
              kParams.velocityTexture.format == VK_FORMAT_R16G16_SFLOAT &&
              kParams.depthTexture.format == VK_FORMAT_R32_SFLOAT &&
              kParams.jitterOffsetX == -0.25f && kParams.jitterOffsetY == 0.375f &&
              kParams.resetHistory == 1 && kParams.inputWidth == 768 && kParams.inputHeight == 432);

}  // namespace

namespace mcla::gpu::xess {

const SrApi* GetSrApi() {
  static const SrApi api{
      .xessVKGetRequiredInstanceExtensions = InstanceRequirements,
      .xessVKGetRequiredDeviceExtensions = DeviceRequirements,
      .xessVKGetRequiredDeviceFeatures = DeviceFeatures,
  };
  return &api;
}

const Statuses& StartupStatus() {
  static const Statuses statuses{};
  return statuses;
}

std::mutex& SrMutex() {
  static std::mutex mutex;
  return mutex;
}

}  // namespace mcla::gpu::xess

int main() {
  Check(!BeginVulkanRequirements(false), "skip optional requirements when disabled");
  Attempt(true, VK_SUCCESS);
  supported_version = VK_API_VERSION_1_2;
  expect_instance_requirements = expect_device_requirements = false;
  Attempt(true, VK_SUCCESS);
  Check(VulkanRequirementsFailure().find("newer Vulkan API") != std::string::npos &&
            !RetryVulkanWithoutXeSS(), "keep an instance refusal through plain creation");
  supported_version = VK_API_VERSION_1_3;
  expect_instance_requirements = true;
  device_extension_available = false;
  Attempt(true, VK_SUCCESS);
  Check(VulkanRequirementsFailure().find(kExtra) != std::string::npos &&
            !RetryVulkanWithoutXeSS(), "keep the unavailable extension name through plain creation");

  device_extension_available = expect_device_requirements = refuse_create = true;
  Attempt(true, VK_ERROR_FEATURE_NOT_PRESENT);
  Check(RetryVulkanWithoutXeSS() && !RetryVulkanWithoutXeSS(), "retry a rejected augmented create once");
  expect_instance_requirements = expect_device_requirements = refuse_create = false;
  Attempt(true, VK_SUCCESS);
  Check(VulkanRequirementsFailure().find("vkCreateDevice returned -8") != std::string::npos,
        "keep the augmented device error after plain Vulkan succeeds");
  std::printf("XeSS Vulkan requirements: %d failure(s)\n", failures);
  return failures != 0;
}
