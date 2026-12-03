#include "nrd_dispatch.h"

#include <plume_vulkan.h>
#if defined(_WIN32)
#include <plume_d3d12.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace plume {
#if defined(_WIN32)
std::unique_ptr<RenderInterface> CreateD3D12Interface();
#endif
}  // namespace plume

namespace {

using namespace mcla::gpu;
using namespace plume;
constexpr uint16_t kWidth = 64;
constexpr uint16_t kHeight = 48;
constexpr auto kFormat = RenderFormat::R32G32B32A32_FLOAT;
using Pixel = std::array<float, 4>;
constexpr size_t kPixelCount = kWidth * kHeight;
constexpr size_t kImageBytes = kPixelCount * sizeof(Pixel);
static_assert(kWidth * sizeof(Pixel) % 256 == 0);

bool Fail(const char* message) {
  std::cerr << "FAIL " << message << '\n';
  return false;
}

struct VulkanValidation {
  PFN_vkGetInstanceProcAddr loader = nullptr;
  PFN_vkCreateDevice create_device = nullptr;
  VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
  bool enabled = false;
  VkPhysicalDeviceFeatures device_features{};
  std::atomic_uint messages{0};

  static VulkanValidation* current;
  static VKAPI_ATTR VkBool32 VKAPI_CALL Message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                               VkDebugUtilsMessageTypeFlagsEXT,
                                               const VkDebugUtilsMessengerCallbackDataEXT* data, void* user) {
    auto& self = *static_cast<VulkanValidation*>(user);
    ++self.messages;
    std::cerr << "Vulkan " << (severity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "error " : "warning ")
              << data->pMessage << '\n';
    return VK_FALSE;
  }

  VkDebugUtilsMessengerCreateInfoEXT MessengerInfo() {
    VkDebugUtilsMessengerCreateInfoEXT info{};
    info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                       VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    info.pfnUserCallback = Message;
    info.pUserData = this;
    return info;
  }

  static VKAPI_ATTR VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo* requested,
                                                       const VkAllocationCallbacks* allocator,
                                                       VkInstance* instance) {
    auto& self = *current;
    bool has_layer = false;
    for (uint32_t i = 0; i < requested->enabledLayerCount; ++i) {
      has_layer |= std::string_view(requested->ppEnabledLayerNames[i]) == "VK_LAYER_KHRONOS_validation";
    }
    if (!has_layer) {
      Fail("Plume must enable VK_LAYER_KHRONOS_validation (use a Debug build with the layer available)");
      return VK_ERROR_LAYER_NOT_PRESENT;
    }
    VkInstanceCreateInfo info = *requested;
    std::vector<const char*> extensions(info.ppEnabledExtensionNames,
                                       info.ppEnabledExtensionNames + info.enabledExtensionCount);
    extensions.push_back(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
    info.enabledExtensionCount = uint32_t(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    constexpr auto sync = VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
    VkValidationFeaturesEXT features{};
    features.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
    features.pNext = requested->pNext;
    features.enabledValidationFeatureCount = 1;
    features.pEnabledValidationFeatures = &sync;
    auto debug = self.MessengerInfo();
    debug.pNext = &features;
    info.pNext = &debug;
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(self.loader(VK_NULL_HANDLE, "vkCreateInstance"));
    const auto result = create(&info, allocator, instance);
    self.enabled = result == VK_SUCCESS;
    return result;
  }

  static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetProc(VkInstance instance, const char* name) {
    if (!instance && std::strcmp(name, "vkCreateInstance") == 0) {
      return reinterpret_cast<PFN_vkVoidFunction>(CreateInstance);
    }
    if (instance && std::strcmp(name, "vkCreateDevice") == 0) {
      current->create_device = reinterpret_cast<PFN_vkCreateDevice>(current->loader(instance, name));
      return reinterpret_cast<PFN_vkVoidFunction>(CreateDevice);
    }
    return current->loader(instance, name);
  }

  static VKAPI_ATTR VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                                     const VkAllocationCallbacks* allocator, VkDevice* device) {
    auto& self = *current;
    if (info->pEnabledFeatures) self.device_features = *info->pEnabledFeatures;
    return self.create_device(physical, info, allocator, device);
  }

  std::unique_ptr<RenderInterface> Open() {
    if (volkInitialize() != VK_SUCCESS) return {};
    current = this;
    loader = vkGetInstanceProcAddr;
    auto render_interface = CreateVulkanInterface({GetProc});
    if (!render_interface || !enabled || !vkCreateDebugUtilsMessengerEXT) return {};
    const auto info = MessengerInfo();
    const auto instance = static_cast<VulkanInterface&>(*render_interface).instance;
    if (vkCreateDebugUtilsMessengerEXT(instance, &info, nullptr, &messenger) != VK_SUCCESS) return {};
    std::cout << "Vulkan validation active: VK_LAYER_KHRONOS_validation, synchronization validation enabled\n";
    return render_interface;
  }

  void Close(RenderInterface& render_interface) {
    vkDestroyDebugUtilsMessengerEXT(static_cast<VulkanInterface&>(render_interface).instance, messenger, nullptr);
  }
};

VulkanValidation* VulkanValidation::current = nullptr;

#if defined(_WIN32)
bool EnableD3D12Validation() {
  ID3D12Debug* debug = nullptr;
  if (FAILED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) return Fail("D3D12 debug layer unavailable");
  debug->EnableDebugLayer();
  debug->Release();
  return true;
}

bool CheckD3D12Messages(ID3D12InfoQueue& info) {
  size_t count = 0;
  std::vector<std::byte> bytes;
  for (uint64_t i = 0; i < info.GetNumStoredMessages(); ++i) {
    SIZE_T size = 0;
    if (FAILED(info.GetMessage(i, nullptr, &size))) return Fail("read D3D12 message size");
    bytes.resize(size);
    auto* message = reinterpret_cast<D3D12_MESSAGE*>(bytes.data());
    if (FAILED(info.GetMessage(i, message, &size))) return Fail("read D3D12 message");
    if (message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING) {
      ++count;
      std::cerr << "D3D12 validation " << message->ID << ' ' << message->pDescription << '\n';
    }
  }
  std::cout << "D3D12 validation warnings/errors=" << count << '\n';
  return count == 0;
}

bool CheckD3D12Format(RenderDevice& device) {
  auto* native = static_cast<D3D12Device&>(device).d3d;
  D3D12_FEATURE_DATA_FORMAT_SUPPORT support{DXGI_FORMAT_R32G32B32A32_FLOAT};
  if (FAILED(native->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)))) return false;
  constexpr auto load = D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_SHADER_LOAD |
                        D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW;
  constexpr auto storage = D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD | D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE;
  std::cout << "RGBA32_FLOAT D3D12 format support1=" << support.Support1 << " support2=" << support.Support2 << '\n';
  return (support.Support1 & load) == load && (support.Support2 & storage) == storage;
}
#endif

bool CheckVulkanFormat(RenderDevice& device, const VkPhysicalDeviceFeatures& enabled) {
  const auto physical = static_cast<VulkanDevice&>(device).physicalDevice;
  VkFormatProperties format{};
  vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R32G32B32A32_SFLOAT, &format);
  constexpr auto required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
                            VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
  std::cout << "RGBA32_FLOAT Vulkan optimal features=" << format.optimalTilingFeatures
            << " enabled storage read/write without format=" << enabled.shaderStorageImageReadWithoutFormat << '/'
            << enabled.shaderStorageImageWriteWithoutFormat << '\n';
  return (format.optimalTilingFeatures & required) == required &&
         enabled.shaderStorageImageReadWithoutFormat && enabled.shaderStorageImageWriteWithoutFormat;
}

struct Image {
  std::unique_ptr<RenderTexture> texture;
  std::unique_ptr<RenderTextureView> view;

  bool Init(RenderDevice& device, RenderTextureFlags flags) {
    texture = device.createTexture(RenderTextureDesc::Texture2D(kWidth, kHeight, 1, kFormat, flags));
    if (texture) view = texture->createTextureView(RenderTextureViewDesc::Texture2D(kFormat));
    return bool(view);
  }

  NrdPlane Plane() const { return {texture.get(), view.get()}; }
};

bool WriteImage(const std::string& name, const Pixel* pixels) {
  std::ofstream image(name, std::ios::binary);
  image << "P6\n" << kWidth << ' ' << kHeight << "\n255\n";
  for (size_t i = 0; i < kPixelCount; ++i) {
    for (size_t channel = 0; channel < 3; ++channel) {
      image.put(static_cast<char>(std::lround(std::clamp(pixels[i][channel], 0.0f, 1.0f) * 255.0f)));
    }
  }
  return bool(image);
}

std::string_view shader_extension;
uint32_t shader_count = 0;

bool SaveShader(const nrd::PipelineDesc& pipeline, const nrd::ComputeShaderDesc& code) {
  const std::string path = "shader-" + std::to_string(shader_count++) + '.' + std::string(shader_extension);
  std::ofstream file(path, std::ios::binary);
  file.write(static_cast<const char*>(code.bytecode), code.size);
  std::cout << "reflection input " << path << ' ' << pipeline.shaderIdentifier << " bytes=" << code.size << '\n';
  return bool(file);
}

nrd::CommonSettings CommonSettings() {
  nrd::CommonSettings common;
  // Column-major fixed LH projection with near 1 and far 100.
  common.viewToClipMatrix[0] = 0.75f;
  common.viewToClipMatrix[5] = 1.0f;
  common.viewToClipMatrix[10] = 100.0f / 99.0f;
  common.viewToClipMatrix[11] = 1.0f;
  common.viewToClipMatrix[14] = -100.0f / 99.0f;
  std::ranges::copy(common.viewToClipMatrix, common.viewToClipMatrixPrev);
  for (int i = 0; i < 16; i += 5) common.worldToViewMatrix[i] = common.worldToViewMatrixPrev[i] = 1.0f;
  common.resourceSize[0] = common.resourceSizePrev[0] = common.rectSize[0] = common.rectSizePrev[0] = kWidth;
  common.resourceSize[1] = common.resourceSizePrev[1] = common.rectSize[1] = common.rectSizePrev[1] = kHeight;
  common.timeDeltaBetweenFrames = 1000.0f / 60.0f;
  return common;
}

bool RunReference(RenderDevice& device, RenderShaderFormat format) {
  constexpr NrdApi api{nrd::GetLibraryDesc, nrd::CreateInstance, nrd::DestroyInstance, nrd::GetInstanceDesc,
                       nrd::SetCommonSettings, nrd::SetDenoiserSettings, nrd::GetComputeDispatches};
  shader_extension = format == RenderShaderFormat::DXIL ? "dxil" : "spv";
  auto dispatch = NrdDispatch::CreateReference(device, format, api, {}, kWidth, kHeight, {}, &std::cout, SaveShader);
  if (!dispatch) return Fail("create NRD dispatcher");

  Image input, output;
  auto upload = device.createBuffer(RenderBufferDesc::UploadBuffer(kImageBytes));
  auto readback = device.createBuffer(RenderBufferDesc::ReadbackBuffer(kImageBytes));
  auto queue = device.createCommandQueue(RenderCommandListType::DIRECT);
  auto list = queue ? queue->createCommandList() : nullptr;
  auto fence = device.createCommandFence();
  constexpr auto storage = RenderTextureFlag::STORAGE | RenderTextureFlag::UNORDERED_ACCESS;
  if (!input.Init(device, RenderTextureFlag::NONE) || !output.Init(device, storage) ||
      !upload || !readback || !queue || !list || !fence) {
    return Fail("allocate fixture resources");
  }
  const auto input_copy = RenderTextureCopyLocation::PlacedFootprint(upload.get(), kFormat, kWidth, kHeight, 1, kWidth, 0);
  const auto output_copy = RenderTextureCopyLocation::PlacedFootprint(readback.get(), kFormat, kWidth, kHeight, 1, kWidth, 0);
  const NrdReferencePlanes planes{input.Plane(), output.Plane()};
  auto common = CommonSettings();
  common.accumulationMode = nrd::AccumulationMode::CLEAR_AND_RESTART;

  list->begin();
  const auto missing = dispatch->Record(*list, common, {{}, output.Plane()});
  list->end();
  if (missing) return Fail("missing IN_SIGNAL published output");
  queue->executeCommandLists(list.get(), fence.get());
  queue->waitForCommandFence(fence.get());
  std::cout << "missing IN_SIGNAL rejected before dispatch; output unpublished\n";

  for (uint32_t frame = 0; frame < 2; ++frame) {
    const float value = frame == 0 ? 0.25f : 0.75f;
    const float expected = frame == 0 ? 0.25f : 0.50f;
    auto* pixels = static_cast<Pixel*>(upload->map());
    if (!pixels) return Fail("map input upload");
    std::fill_n(pixels, kPixelCount, Pixel{value, value, value, value});
    upload->unmap();

    common.frameIndex = frame;
    common.accumulationMode = frame == 0 ? nrd::AccumulationMode::CLEAR_AND_RESTART : nrd::AccumulationMode::CONTINUE;
    std::cout << "frame=" << frame << " rect=" << kWidth << 'x' << kHeight << " input=" << value << '\n';
    list->begin();
    list->barriers(RenderBarrierStage::COPY, RenderTextureBarrier(input.texture.get(), RenderTextureLayout::COPY_DEST));
    list->copyTextureRegion(RenderTextureCopyLocation::Subresource(input.texture.get()), input_copy);
    auto recorded = dispatch->Record(*list, common, planes);
    if (!recorded || recorded->output().texture != output.texture.get()) {
      list->end();
      return Fail("record REFERENCE");
    }
    auto* published = recorded->output().texture;
    std::cout << "  barrier OUT_SIGNAL storage -> transfer source; copy to readback and wait for fence\n";
    list->barriers(RenderBarrierStage::COPY, RenderTextureBarrier(published, RenderTextureLayout::COPY_SOURCE));
    list->copyTextureRegion(output_copy, RenderTextureCopyLocation::Subresource(published));
    list->end();
    queue->executeCommandLists(list.get(), fence.get());
    queue->waitForCommandFence(fence.get());

    const auto* result = static_cast<const Pixel*>(readback->map());
    if (!result) return Fail("map output readback");
    float max_error = 0;
    size_t mismatches = 0;
    for (size_t i = 0; i < kPixelCount; ++i) {
      bool pixel_matches = true;
      for (float channel : result[i]) {
        const float error = std::abs(channel - expected);
        pixel_matches &= std::isfinite(error) && error <= 1e-6f;
        if (std::isfinite(error)) max_error = std::max(max_error, error);
      }
      if (!pixel_matches) ++mismatches;
    }
    const bool saved = mismatches == 0 && WriteImage("reference-" + std::to_string(frame) + ".ppm", result);
    readback->unmap();
    std::cout << "frame=" << frame << " expected=" << expected << " pixels=" << kPixelCount
              << " max_abs_error=" << max_error << " mismatches=" << mismatches << '\n';
    if (mismatches || !saved) return Fail("REFERENCE readback");
  }
  return true;
}

bool RunVulkan(const char* adapter) {
  VulkanValidation validation;
  auto render_interface = validation.Open();
  if (!render_interface) return Fail("open Vulkan with validation");
  auto device = render_interface->createDevice(adapter);
  if (device) std::cout << "adapter=" << device->getDescription().name << '\n';
  const bool format_ok = device && CheckVulkanFormat(*device, validation.device_features);
  const bool passed = format_ok && RunReference(*device, RenderShaderFormat::SPIRV);
  device.reset();
  validation.Close(*render_interface);
  render_interface.reset();
  std::cout << "Vulkan validation warnings/errors=" << validation.messages.load() << '\n';
  if (!format_ok) return Fail("Vulkan device or RGBA32_FLOAT support");
  return passed && validation.messages == 0;
}

#if defined(_WIN32)
bool RunD3D12(const char* adapter) {
  if (!EnableD3D12Validation()) return false;
  auto render_interface = CreateD3D12Interface();
  auto device = render_interface ? render_interface->createDevice(adapter) : nullptr;
  if (!device) return Fail("open D3D12 device");
  auto* native = static_cast<D3D12Device&>(*device).d3d;
  ID3D12InfoQueue* info = nullptr;
  if (FAILED(native->QueryInterface(IID_PPV_ARGS(&info)))) return Fail("D3D12 debug message queue unavailable");
  std::cout << "D3D12 debug layer active; adapter=" << device->getDescription().name << '\n';
  const bool format_ok = CheckD3D12Format(*device);
  const bool passed = format_ok && RunReference(*device, RenderShaderFormat::DXIL);
  device.reset();
  const bool valid = CheckD3D12Messages(*info);
  info->Release();
  if (!format_ok) return Fail("D3D12 RGBA32_FLOAT support");
  return passed && valid;
}
#endif

}  // namespace

int main(int argc, char** argv) {
  std::cout << std::unitbuf;
  if ((argc == 3 || argc == 4) && std::string_view(argv[2]) == "reference") {
    const std::string_view backend = argv[1];
    const char* adapter = argc == 4 ? argv[3] : "";
    if (backend == "vulkan") return RunVulkan(adapter) ? 0 : 1;
#if defined(_WIN32)
    if (backend == "d3d12") return RunD3D12(adapter) ? 0 : 1;
#endif
  }
  std::cerr << "Usage: larecomp_nrd_dispatch_test {d3d12|vulkan} reference [adapter]\n";
  return 2;
}
