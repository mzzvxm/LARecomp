#include "nrd_dispatch.h"
#include "denoiser_history.h"
#include "nrd_component.h"
#include "nrd_occlusion_api.h"
#include "nrd_sigma_api.h"

#include <plume_render_interface_builders.h>
#include <plume_vulkan.h>
#if defined(LARECOMP_NRD_TEST_HAS_VULKAN)
#include "nrd_dispatch_fixture_spv.h"
#endif
#if defined(LARECOMP_NRD_TEST_HAS_D3D12)
#include "nrd_dispatch_fixture_dxil.h"
#endif
#if defined(_WIN32)
#include <plume_d3d12.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <mutex>
#include <span>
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
constexpr NrdApi kNrd{nrd::GetLibraryDesc, nrd::CreateInstance, nrd::DestroyInstance, nrd::GetInstanceDesc,
                     nrd::SetCommonSettings, nrd::SetDenoiserSettings, nrd::GetComputeDispatches};
constexpr auto kStorage = RenderTextureFlag::STORAGE | RenderTextureFlag::UNORDERED_ACCESS;

bool Fail(const char* message) {
  std::cerr << "FAIL " << message << '\n';
  return false;
}

struct VulkanValidation {
  PFN_vkGetInstanceProcAddr loader = nullptr;
  PFN_vkCreateDevice create_device = nullptr;
  PFN_vkCreateDescriptorPool create_descriptor_pool = nullptr;
  PFN_vkDestroyDescriptorPool destroy_descriptor_pool = nullptr;
  uint32_t descriptor_pools = 0;
  VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
  bool enabled = false;
  bool need_timeline = false;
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
    if (instance && std::strcmp(name, "vkCreateDescriptorPool") == 0) {
      current->create_descriptor_pool = reinterpret_cast<PFN_vkCreateDescriptorPool>(current->loader(instance, name));
      return reinterpret_cast<PFN_vkVoidFunction>(CreateDescriptorPool);
    }
    if (instance && std::strcmp(name, "vkDestroyDescriptorPool") == 0) {
      current->destroy_descriptor_pool = reinterpret_cast<PFN_vkDestroyDescriptorPool>(current->loader(instance, name));
      return reinterpret_cast<PFN_vkVoidFunction>(DestroyDescriptorPool);
    }
    return current->loader(instance, name);
  }

  static VKAPI_ATTR VkResult VKAPI_CALL CreateDescriptorPool(VkDevice device, const VkDescriptorPoolCreateInfo* info,
                                                             const VkAllocationCallbacks* allocator,
                                                             VkDescriptorPool* pool) {
    const auto result = current->create_descriptor_pool(device, info, allocator, pool);
    if (result == VK_SUCCESS) ++current->descriptor_pools;
    return result;
  }

  static VKAPI_ATTR void VKAPI_CALL DestroyDescriptorPool(VkDevice device, VkDescriptorPool pool,
                                                         const VkAllocationCallbacks* allocator) {
    current->destroy_descriptor_pool(device, pool, allocator);
    if (pool) --current->descriptor_pools;
  }

  static VKAPI_ATTR VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                                     const VkAllocationCallbacks* allocator, VkDevice* device) {
    auto& self = *current;
    if (info->pEnabledFeatures) self.device_features = *info->pEnabledFeatures;
    if (!self.need_timeline) return self.create_device(physical, info, allocator, device);
    for (auto* feature = static_cast<const VkBaseInStructure*>(info->pNext); feature; feature = feature->pNext) {
      if (feature->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES) {
        if (!reinterpret_cast<const VkPhysicalDeviceTimelineSemaphoreFeatures*>(feature)->timelineSemaphore) {
          return VK_ERROR_FEATURE_NOT_PRESENT;
        }
        return self.create_device(physical, info, allocator, device);
      }
    }
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline{};
    timeline.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES;
    VkPhysicalDeviceFeatures2 supported{};
    supported.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    supported.pNext = &timeline;
    vkGetPhysicalDeviceFeatures2(physical, &supported);
    if (!timeline.timelineSemaphore) return VK_ERROR_FEATURE_NOT_PRESENT;
    auto enabled = *info;
    timeline.pNext = const_cast<void*>(info->pNext);
    enabled.pNext = &timeline;
    return self.create_device(physical, &enabled, allocator, device);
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
bool EnableD3D12Validation(bool gpu_based) {
  ID3D12Debug* debug = nullptr;
  if (FAILED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) return Fail("D3D12 debug layer unavailable");
  debug->EnableDebugLayer();
  if (gpu_based) {
    ID3D12Debug1* debug1 = nullptr;
    if (FAILED(debug->QueryInterface(IID_PPV_ARGS(&debug1)))) {
      debug->Release();
      return Fail("D3D12 GPU-based validation unavailable");
    }
    debug1->SetEnableGPUBasedValidation(TRUE);
    debug1->Release();
    std::cout << "D3D12 GPU-based validation enabled before device creation\n";
  }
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

  bool Init(RenderDevice& device, RenderTextureFlags flags, uint16_t width = kWidth, uint16_t height = kHeight,
            RenderFormat format = kFormat) {
    texture = device.createTexture(RenderTextureDesc::Texture2D(width, height, 1, format, flags));
    if (texture) view = texture->createTextureView(RenderTextureViewDesc::Texture2D(format));
    return bool(view);
  }

  NrdPlane Plane() const { return {texture.get(), view.get()}; }
};

bool WriteImage(const std::string& name, const Pixel* pixels, uint16_t width = kWidth, uint16_t height = kHeight) {
  std::ofstream image(name, std::ios::binary);
  image << "P6\n" << width << ' ' << height << "\n255\n";
  for (size_t i = 0; i < size_t(width) * height; ++i) {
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

nrd::CommonSettings CommonSettings(uint16_t width = kWidth, uint16_t height = kHeight) {
  nrd::CommonSettings common;
  // Column-major fixed LH projection with near 1 and far 100.
  common.viewToClipMatrix[0] = float(height) / width;
  common.viewToClipMatrix[5] = 1.0f;
  common.viewToClipMatrix[10] = 100.0f / 99.0f;
  common.viewToClipMatrix[11] = 1.0f;
  common.viewToClipMatrix[14] = -100.0f / 99.0f;
  std::ranges::copy(common.viewToClipMatrix, common.viewToClipMatrixPrev);
  for (int i = 0; i < 16; i += 5) common.worldToViewMatrix[i] = common.worldToViewMatrixPrev[i] = 1.0f;
  common.resourceSize[0] = common.resourceSizePrev[0] = common.rectSize[0] = common.rectSizePrev[0] = width;
  common.resourceSize[1] = common.resourceSizePrev[1] = common.rectSize[1] = common.rectSizePrev[1] = height;
  common.timeDeltaBetweenFrames = 1000.0f / 60.0f;
  return common;
}

bool RunReference(RenderDevice& device, RenderShaderFormat format) {
  shader_extension = format == RenderShaderFormat::DXIL ? "dxil" : "spv";
  auto dispatch = NrdDispatch::CreateReference(device, format, kNrd, {}, kWidth, kHeight, {}, &std::cout, SaveShader);
  if (!dispatch) return Fail("create NRD dispatcher");

  Image input, output;
  auto upload = device.createBuffer(RenderBufferDesc::UploadBuffer(kImageBytes));
  auto readback = device.createBuffer(RenderBufferDesc::ReadbackBuffer(kImageBytes));
  auto queue = device.createCommandQueue(RenderCommandListType::DIRECT);
  auto list = queue ? queue->createCommandList() : nullptr;
  auto fence = device.createCommandFence();
  if (!input.Init(device, RenderTextureFlag::NONE) || !output.Init(device, kStorage) ||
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
    recorded->MarkSubmitted();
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

constexpr uint16_t kFilterWidth = 128;
constexpr uint16_t kFilterHeight = 96;
constexpr uint16_t kResizedWidth = 129;
constexpr uint16_t kResizedHeight = 97;
constexpr uint32_t kFilterFrames = 32;
constexpr uint32_t kSeed = 0x45a7725du;
constexpr float kDark = 0.30f;
constexpr float kBright = 0.70f;
constexpr float kNoise = 0.20f;
constexpr float kMinimumStep = 0.8f;
constexpr uint32_t kScoreStart = 24;

struct FilterFormat {
  const char* label;
  VkFormat vulkan;
#if defined(_WIN32)
  DXGI_FORMAT d3d12;
#endif
};

#if defined(_WIN32)
#define FILTER_FORMAT(label, vk, dx) {label, vk, dx}
#else
#define FILTER_FORMAT(label, vk, dx) {label, vk}
#endif
constexpr FilterFormat kFilterFormats[] = {
    FILTER_FORMAT("R8_UNORM", VK_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UNORM),
    FILTER_FORMAT("R8_UINT", VK_FORMAT_R8_UINT, DXGI_FORMAT_R8_UINT),
    FILTER_FORMAT("R16_UINT", VK_FORMAT_R16_UINT, DXGI_FORMAT_R16_UINT),
    FILTER_FORMAT("R16_FLOAT", VK_FORMAT_R16_SFLOAT, DXGI_FORMAT_R16_FLOAT),
    FILTER_FORMAT("R32_FLOAT", VK_FORMAT_R32_SFLOAT, DXGI_FORMAT_R32_FLOAT),
    FILTER_FORMAT("RGBA16_FLOAT", VK_FORMAT_R16G16B16A16_SFLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT),
    FILTER_FORMAT("RGB10A2_UNORM", VK_FORMAT_A2B10G10R10_UNORM_PACK32, DXGI_FORMAT_R10G10B10A2_UNORM),
};
#undef FILTER_FORMAT

bool CheckFilterFormats(RenderDevice& device, RenderShaderFormat format) {
  for (const auto& entry : kFilterFormats) {
#if defined(_WIN32)
    if (format == RenderShaderFormat::DXIL) {
      auto* native = static_cast<D3D12Device&>(device).d3d;
      D3D12_FEATURE_DATA_FORMAT_SUPPORT support{entry.d3d12};
      if (FAILED(native->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)))) return false;
      constexpr auto features1 = D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_SHADER_LOAD |
                                 D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW;
      std::cout << "format " << entry.label << " D3D12 support1=" << support.Support1
                << " support2=" << support.Support2 << '\n';
      if ((support.Support1 & features1) != features1 || !(support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE)) {
        return false;
      }
      continue;
    }
#endif
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(static_cast<VulkanDevice&>(device).physicalDevice, entry.vulkan, &properties);
    constexpr auto required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
                              VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    std::cout << "format " << entry.label << " Vulkan optimal=" << properties.optimalTilingFeatures << '\n';
    if ((properties.optimalTilingFeatures & required) != required) return false;
  }
  return true;
}

NrdAllocationProbe AllocationProbe(RenderShaderFormat format) {
#if defined(_WIN32)
  if (format == RenderShaderFormat::DXIL) {
    return {
        [](const RenderTexture& texture) -> uint64_t {
          const auto* allocation = static_cast<const D3D12Texture&>(texture).allocation;
          return allocation ? allocation->GetSize() : 0;
        },
        [](const RenderBuffer& buffer) -> uint64_t {
          const auto* allocation = static_cast<const D3D12Buffer&>(buffer).allocation;
          return allocation ? allocation->GetSize() : 0;
        },
    };
  }
#endif
  return {
      [](const RenderTexture& texture) -> uint64_t { return static_cast<const VulkanTexture&>(texture).allocationInfo.size; },
      [](const RenderBuffer& buffer) -> uint64_t { return static_cast<const VulkanBuffer&>(buffer).allocationInfo.size; },
  };
}

uint32_t Align(uint32_t value, uint32_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

Pixel NoisySignal(uint32_t width, uint32_t x, uint32_t y, uint32_t frame, float dark = kDark) {
  const uint32_t edge = width / 2;
  const uint32_t start = x < edge ? 0 : edge;
  const uint32_t end = x < edge ? edge : width;
  const uint32_t local = x - start;
  // Pair signs inside each patch so the noise has exactly zero patch mean on each frame.
  uint32_t key = kSeed + (local / 2) * 0x7feb352du + y * 0x846ca68bu + frame * 0x9e3779b9u + start;
  key ^= key >> 16;
  key *= 0x21f0aaadu;
  key ^= key >> 15;
  const bool positive = ((key ^ local) & 1u) != 0;
  const float noise = (local ^ 1u) >= end - start ? 0.0f : (positive ? kNoise : -kNoise);
  // Achromatic radiance packs as (Y, 0, 0). A hit at half the NRD 4.18.1
  // normalization distance packs as 0.5.
  return {(x < edge ? dark : kBright) + noise, 0.0f, 0.0f, 0.5f};
}

Pixel LinearSignal(const Pixel& packed) {
  const auto [y, co, cg, distance] = packed;
  // G differs from the R/B midpoint by twice Cg. Co is half the R/B difference.
  const float green = y + cg;
  const float red_blue_midpoint = 2.0f * y - green;
  return {std::max(0.0f, co + red_blue_midpoint), std::max(0.0f, green),
          std::max(0.0f, red_blue_midpoint - co), distance};
}

struct Consumer {
  RenderDescriptorSetBuilder bindings;
  std::unique_ptr<RenderPipelineLayout> layout;
  std::unique_ptr<RenderPipeline> pipeline;
  uint32_t source = 0;
  uint32_t destination = 0;

  bool Init(RenderDevice& device, RenderShaderFormat format) {
    bindings.begin();
    source = bindings.addTexture(0);
    destination = bindings.addReadWriteTexture(1);
    bindings.end();
    RenderPipelineLayoutBuilder builder;
    builder.begin();
    builder.addDescriptorSet(bindings);
    builder.end();
    layout = builder.create(&device);
    const void* code = nullptr;
    size_t size = 0;
#if defined(LARECOMP_NRD_TEST_HAS_VULKAN)
    if (format == RenderShaderFormat::SPIRV) {
      code = nrd_fixture_spv;
      size = sizeof(nrd_fixture_spv);
    }
#endif
#if defined(LARECOMP_NRD_TEST_HAS_D3D12)
    if (format == RenderShaderFormat::DXIL) {
      code = nrd_fixture_dxil;
      size = sizeof(nrd_fixture_dxil);
    }
#endif
    auto shader = code ? device.createShader(code, size, "main", format) : nullptr;
    if (layout && shader) pipeline = device.createComputePipeline({layout.get(), shader.get(), 8, 8, 1});
    return bool(pipeline);
  }
};

struct FilterImages {
  enum Plane { Motion, Normal, Depth, Raw, Output, Consumed };
  static constexpr RenderFormat formats[] = {
      kFormat, RenderFormat::R10G10B10A2_UNORM, RenderFormat::R32_FLOAT, kFormat, kFormat, kFormat};
  std::array<Image, std::size(formats)> images;
  std::unique_ptr<RenderBuffer> upload;
  std::unique_ptr<RenderBuffer> readback;
  std::unique_ptr<RenderDescriptorSet> consumer_set;
  std::array<uint32_t, 4> offsets{};
  std::array<uint32_t, std::size(formats)> pitches{};
  uint16_t width;
  uint16_t height;
  NrdAllocationBytes guides{0, 0};
  NrdAllocationBytes outputs{0, 0};
  NrdAllocationBytes staging{0, 0};

  FilterImages(uint16_t w, uint16_t h) : width(w), height(h) {}

  bool Init(RenderDevice& device, const Consumer& consumer, NrdAllocationProbe probe) {
    uint32_t upload_size = 0;
    for (size_t i = 0; i < images.size(); ++i) {
      const uint32_t pixel_bytes = RenderFormatSize(formats[i]);
      const auto flags = i == Motion || i >= Output ? kStorage : RenderTextureFlag::NONE;
      if (!images[i].Init(device, flags, width, height, formats[i])) return false;
      auto& bytes = i >= Output ? outputs : guides;
      bytes.logical += uint64_t(width) * height * pixel_bytes;
      *bytes.allocated += probe.texture(*images[i].texture);
      pitches[i] = Align(uint32_t(width) * pixel_bytes, 256);
      if (i < offsets.size()) {
        offsets[i] = Align(upload_size, 512);
        upload_size = offsets[i] + pitches[i] * height;
      }
    }
    const uint32_t read_size = pitches[Consumed] * height;
    upload = device.createBuffer(RenderBufferDesc::UploadBuffer(upload_size));
    readback = device.createBuffer(RenderBufferDesc::ReadbackBuffer(read_size));
    consumer_set = consumer.bindings.create(&device);
    if (!upload || !readback || !consumer_set) return false;
    staging = {uint64_t(upload_size) + read_size, probe.buffer(*upload) + probe.buffer(*readback)};
    return *guides.allocated && *outputs.allocated && *staging.allocated;
  }

  bool Fill(uint32_t frame, const Pixel& motion = {}, float dark = kDark, float fixed_depth = 0.0f) {
    auto* bytes = static_cast<std::byte*>(upload->map());
    if (!bytes) return false;
    // NRD 4.18.1's linear-roughness encoding for (0, 0, -1), roughness 1 and material 0
    // yields (0.5, 0.5, 0, 0). Quantize only the two nonzero channels.
    constexpr uint32_t packed_normal = 512u | (512u << 10);
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        const float depth = fixed_depth > 0.0f ? fixed_depth : (x < width / 2 ? 6.0f : 16.0f);
        const Pixel raw = NoisySignal(width, x, y, frame, dark);
        std::memcpy(bytes + offsets[Motion] + y * pitches[Motion] + x * sizeof(motion), &motion, sizeof(motion));
        std::memcpy(bytes + offsets[Normal] + y * pitches[Normal] + x * sizeof(packed_normal), &packed_normal, sizeof(packed_normal));
        std::memcpy(bytes + offsets[Depth] + y * pitches[Depth] + x * sizeof(depth), &depth, sizeof(depth));
        std::memcpy(bytes + offsets[Raw] + y * pitches[Raw] + x * sizeof(raw), &raw, sizeof(raw));
      }
    }
    upload->unmap();
    return true;
  }

  void Upload(RenderCommandList& list) const {
    for (size_t i = 0; i < offsets.size(); ++i) {
      const auto dst = RenderTextureCopyLocation::Subresource(images[i].texture.get());
      const auto src = RenderTextureCopyLocation::PlacedFootprint(
          upload.get(), formats[i], width, height, 1, pitches[i] / RenderFormatSize(formats[i]), offsets[i]);
      list.barriers(RenderBarrierStage::COPY, RenderTextureBarrier(images[i].texture.get(), RenderTextureLayout::COPY_DEST));
      list.copyTextureRegion(dst, src);
    }
  }

  NrdDiffusePlanes Planes() const {
    return {images[Motion].Plane(), images[Normal].Plane(), images[Depth].Plane(),
            images[Raw].Plane(), images[Output].Plane()};
  }

  void Consume(RenderCommandList& list, const Consumer& consumer, NrdPlane source) {
    const auto destination = images[Consumed].Plane();
    const RenderTextureBarrier barriers[] = {
        {source.texture, RenderTextureLayout::SHADER_READ}, {destination.texture, RenderTextureLayout::GENERAL}};
    list.barriers(RenderBarrierStage::COMPUTE, barriers, 2);
    consumer_set->setTexture(consumer.source, source.texture, RenderTextureLayout::SHADER_READ, source.view);
    consumer_set->setTexture(consumer.destination, destination.texture, RenderTextureLayout::GENERAL, destination.view);
    list.setComputePipelineLayout(consumer.layout.get());
    list.setComputeDescriptorSet(consumer_set.get(), 0);
    list.setPipeline(consumer.pipeline.get());
    list.dispatch((width + 7) / 8, (height + 7) / 8, 1);

    CopyBack(list, Consumed, *readback);
  }

  void CopyBack(RenderCommandList& list, Plane plane, RenderBuffer& buffer, uint32_t offset = 0) const {
    auto* texture = images[plane].texture.get();
    list.barriers(RenderBarrierStage::COPY, RenderBufferBarrier(&buffer, RenderBufferAccess::WRITE),
                  RenderTextureBarrier(texture, RenderTextureLayout::COPY_SOURCE));
    list.copyTextureRegion(RenderTextureCopyLocation::PlacedFootprint(
                               &buffer, kFormat, width, height, 1, uint32_t(pitches[plane] / sizeof(Pixel)), offset),
                           RenderTextureCopyLocation::Subresource(texture));
  }

  bool Read(std::vector<Pixel>& pixels, RenderBuffer& buffer, uint32_t offset = 0) const {
    const auto* bytes = static_cast<const std::byte*>(buffer.map());
    if (!bytes) return false;
    pixels.resize(size_t(width) * height);
    for (uint32_t y = 0; y < height; ++y) {
      std::memcpy(pixels.data() + y * width, bytes + offset + y * pitches[Consumed], width * sizeof(Pixel));
    }
    buffer.unmap();
    return true;
  }
};

// Test-only GPU gate. It keeps the first submitted list and its successor
// outstanding until the CPU has checked both fences and the retired owners.
struct SubmissionGate {
  VkDevice vk_device = VK_NULL_HANDLE;
  VkSemaphore semaphore = VK_NULL_HANDLE;
  VulkanQueue* vk_queue = nullptr;
  std::unique_ptr<RenderCommandFence> d3d_gate;
  bool open = false;

  ~SubmissionGate() {
    Release();
    if (semaphore) {
      std::scoped_lock lock(*vk_queue->mutex);
      vkQueueWaitIdle(vk_queue->vk);
      vkDestroySemaphore(vk_device, semaphore, nullptr);
    }
  }

  bool Init(RenderDevice& device, RenderCommandQueue& queue, RenderShaderFormat format) {
#if defined(_WIN32)
    if (format == RenderShaderFormat::DXIL) {
      d3d_gate = device.createCommandFence();
      auto* native = d3d_gate ? static_cast<D3D12CommandFence&>(*d3d_gate).d3d : nullptr;
      return native && SUCCEEDED(static_cast<D3D12CommandQueue&>(queue).d3d->Wait(native, 1));
    }
#endif
    vk_device = static_cast<VulkanDevice&>(device).vk;
    vk_queue = static_cast<VulkanCommandQueue&>(queue).queue;
    VkSemaphoreTypeCreateInfo type{};
    type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    info.pNext = &type;
    if (vkCreateSemaphore(vk_device, &info, nullptr, &semaphore) != VK_SUCCESS) return false;
    constexpr uint64_t value = 1;
    VkTimelineSemaphoreSubmitInfo timeline{};
    timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    timeline.waitSemaphoreValueCount = 1;
    timeline.pWaitSemaphoreValues = &value;
    constexpr VkPipelineStageFlags stages = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.pNext = &timeline;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &semaphore;
    submit.pWaitDstStageMask = &stages;
    std::scoped_lock lock(*vk_queue->mutex);
    return vkQueueSubmit(vk_queue->vk, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS;
  }

  bool Release() {
    if (open) return true;
    open = true;
#if defined(_WIN32)
    if (d3d_gate) {
      auto* native = static_cast<D3D12CommandFence&>(*d3d_gate).d3d;
      return native && SUCCEEDED(native->Signal(1));
    }
#endif
    if (!semaphore) return true;
    VkSemaphoreSignalInfo signal{};
    signal.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
    signal.semaphore = semaphore;
    signal.value = 1;
    return vkSignalSemaphore(vk_device, &signal) == VK_SUCCESS;
  }

  bool Pending(const RenderCommandFence& fence) const {
#if defined(_WIN32)
    if (d3d_gate) {
      const auto& native = static_cast<const D3D12CommandFence&>(fence);
      return native.fenceValue > 0 && native.d3d->GetCompletedValue() < native.fenceValue;
    }
#endif
    return vkGetFenceStatus(vk_device, static_cast<const VulkanCommandFence&>(fence).vk) == VK_NOT_READY;
  }
};

struct FilterSlot {
  RenderCommandQueue& queue;
  std::unique_ptr<RenderCommandList> list;
  std::unique_ptr<RenderCommandFence> fence;
  std::shared_ptr<FilterImages> images;
  std::weak_ptr<FilterImages> external;
  std::unique_ptr<NrdDispatch::Frame> recorded;
  uint32_t index = 0;
  bool pending = false;

  explicit FilterSlot(RenderCommandQueue& q) : queue(q) {}
  ~FilterSlot() {
    if (pending) queue.waitForCommandFence(fence.get());
  }

  bool Init(RenderDevice& device, const Consumer& consumer, NrdAllocationProbe probe, uint16_t w, uint16_t h) {
    list = queue.createCommandList();
    fence = device.createCommandFence();
    images = std::make_shared<FilterImages>(w, h);
    external = images;
    return list && fence && images->Init(device, consumer, probe);
  }

  bool Submit(NrdDispatch& dispatch, const Consumer& consumer, uint32_t frame, bool reset, float dark = kDark) {
    if (pending || !images || !images->Fill(frame, {}, dark)) return false;
    index = frame;
    list->begin();
    images->Upload(*list);
    auto common = CommonSettings(images->width, images->height);
    common.frameIndex = frame;
    common.accumulationMode = reset ? nrd::AccumulationMode::CLEAR_AND_RESTART : nrd::AccumulationMode::CONTINUE;
    const auto planes = images->Planes();
    recorded = dispatch.RecordDiffuse(*list, common, planes, {images, true});
    if (!recorded || recorded->output().texture != planes.output.texture) {
      list->end();
      return Fail("filter output publication");
    }
    // This pass rebinds the caller's layout, set and pipeline after NRD.
    images->Consume(*list, consumer, recorded->output());
    list->end();
    queue.executeCommandLists(list.get(), fence.get());
    recorded->MarkSubmitted();
    pending = true;
    return true;
  }

  bool Complete(std::vector<Pixel>& pixels, std::string_view label, bool verbose = false) {
    if (!pending) return false;
    queue.waitForCommandFence(fence.get());
    pending = false;
    auto retained = external.lock();
    if (!retained || !retained->Read(pixels, *retained->readback)) return Fail("filter readback");
    if (recorded) {
      auto timing = recorded->ReadTiming();
      if (!timing) return Fail("filter timestamps");
      std::cout << label << " frame=" << index << " dispatches=" << recorded->dispatch_count()
                << " storage-to-storage=" << recorded->same_layout_writes()
                << " dispatch_ns=" << timing->total_nanoseconds << '\n';
      if (verbose) {
        for (const auto& pass : timing->passes) {
          std::cout << "  " << pass.name << " ns=" << pass.nanoseconds << '\n';
        }
      }
    }
    recorded.reset();
    return true;
  }
};

void PrintBytes(std::string_view name, const NrdAllocationBytes& bytes) {
  std::cout << ' ' << name << '=' << bytes.logical << '/' << bytes.allocated.value_or(0);
}

bool LogBytes(std::string_view label, const FilterSlot& slot) {
  const auto images = slot.external.lock();
  if (!images || !slot.recorded) return false;
  const auto pools = slot.recorded->pool_bytes();
  const auto uploads = slot.recorded->constant_upload_bytes();
  std::cout << label << " bytes logical/allocated";
  PrintBytes("permanent", pools.permanent);
  PrintBytes("transient", pools.transient);
  PrintBytes("constant-upload", uploads);
  PrintBytes("guides-and-raw", images->guides);
  PrintBytes("output-and-consumer", images->outputs);
  PrintBytes("staging-and-readback", images->staging);
  std::cout << '\n';
  return pools.permanent.allocated.value_or(0) && pools.transient.allocated.value_or(0) && uploads.allocated.value_or(0);
}

uint64_t AllocatedBytes(const FilterSlot& slot) {
  const auto images = slot.external.lock();
  const auto pools = slot.recorded->pool_bytes();
  return pools.permanent.allocated.value_or(0) + pools.transient.allocated.value_or(0) +
         slot.recorded->constant_upload_bytes().allocated.value_or(0) + *images->guides.allocated +
         *images->outputs.allocated + *images->staging.allocated;
}

bool Compare(std::string_view label, const std::vector<Pixel>& actual, const std::vector<Pixel>& expected,
             float tolerance) {
  if (actual.size() != expected.size()) return Fail("compare extent");
  float max_error = 0;
  size_t mismatches = 0;
  for (size_t i = 0; i < actual.size(); ++i) {
    bool match = true;
    for (size_t channel = 0; channel < actual[i].size(); ++channel) {
      const float error = std::abs(actual[i][channel] - expected[i][channel]);
      match &= std::isfinite(error) && error <= tolerance;
      if (std::isfinite(error)) max_error = std::max(max_error, error);
    }
    mismatches += !match;
  }
  std::cout << label << " pixels=" << actual.size() << " max_abs_error=" << max_error
            << " tolerance=" << tolerance << " mismatches=" << mismatches << '\n';
  return mismatches == 0;
}

std::vector<Pixel> RawPixels(uint32_t width, uint32_t height, uint32_t frame) {
  std::vector<Pixel> result(size_t(width) * height);
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) result[y * width + x] = NoisySignal(width, x, y, frame);
  }
  return result;
}

struct PreparationCounts {
  uint32_t allocations = 0;
  uint32_t descriptors = 0;
  bool operator==(const PreparationCounts&) const = default;
};

PreparationCounts CountPreparations(RenderDevice& device, RenderShaderFormat format) {
#if defined(_WIN32)
  if (format == RenderShaderFormat::DXIL) {
    auto& native = static_cast<D3D12Device&>(device);
    D3D12MA::TotalStatistics stats{};
    native.allocator->CalculateStatistics(&stats);
    return {stats.Total.Stats.AllocationCount,
            native.viewHeapAllocator->heapSize - native.viewHeapAllocator->freeSize +
                native.samplerHeapAllocator->heapSize - native.samplerHeapAllocator->freeSize};
  }
#endif
  VmaTotalStatistics stats{};
  vmaCalculateStatistics(static_cast<VulkanDevice&>(device).allocator, &stats);
  return {stats.total.statistics.allocationCount, VulkanValidation::current->descriptor_pools};
}

struct FailPass {
  RenderDevice& device;
  RenderShaderFormat format;
  PreparationCounts during;

  static bool Allow(void* context, uint32_t pass_index) {
    // NRD 4.18.1 schedules its clears of output and motion before this pass.
    if (pass_index != 12) return true;
    auto& self = *static_cast<FailPass*>(context);
    self.during = CountPreparations(self.device, self.format);
    std::cout << "injected failure inside PreparePass at pass " << pass_index + 1 << '\n';
    return false;
  }
};

bool CheckFailures(RenderDevice& device, RenderShaderFormat format, FilterSlot& slot, NrdDispatch& dispatch,
                   const Consumer& consumer) {
  constexpr Pixel motion_sentinel{0.0625f, -0.125f, 0.25f, 1.0f};
  constexpr Pixel output_sentinel{0.125f, 0.25f, 0.375f, 0.5f};
  auto& images = *slot.images;
  const uint32_t pitch = images.pitches[FilterImages::Output];
  const uint32_t slice = Align(pitch * images.height, 512);
  auto upload = device.createBuffer(RenderBufferDesc::UploadBuffer(slice));
  auto readback = device.createBuffer(RenderBufferDesc::ReadbackBuffer(2ull * slice));
  auto* bytes = upload ? static_cast<std::byte*>(upload->map()) : nullptr;
  if (!bytes || !readback) return Fail("allocate failure sentinel buffers");
  for (uint32_t y = 0; y < images.height; ++y) {
    for (uint32_t x = 0; x < images.width; ++x) {
      std::memcpy(bytes + y * pitch + x * sizeof(Pixel), &output_sentinel, sizeof(Pixel));
    }
  }
  upload->unmap();
  const auto expected_raw = RawPixels(images.width, images.height, kFilterFrames);
  const std::vector<Pixel> expected_output(expected_raw.size(), output_sentinel);
  const std::vector<Pixel> expected_motion(expected_raw.size(), motion_sentinel);
  std::vector<Pixel> pixels;
  const char* labels[] = {"missing guide", "middle-pass preparation failure", "continue after failed reset"};
  for (uint32_t attempt = 0; attempt < std::size(labels); ++attempt) {
    if (!images.Fill(kFilterFrames, motion_sentinel)) return Fail("fill failure sentinels");
    const auto before = CountPreparations(device, format);
    FailPass injection{device, format};
    NrdRecordOptions options{slot.images, true};
    auto planes = images.Planes();
    auto common = CommonSettings(images.width, images.height);
    common.frameIndex = kFilterFrames;
    common.accumulationMode = nrd::AccumulationMode::CONTINUE;
    if (attempt == 0) planes.normal_roughness = {};
    if (attempt == 1) {
      common.accumulationMode = nrd::AccumulationMode::CLEAR_AND_RESTART;
      options.test_finish_pass = FailPass::Allow;
      options.test_context = &injection;
    }

    auto& list = *slot.list;
    list.begin();
    images.Upload(list);
    list.barriers(RenderBarrierStage::COPY, RenderTextureBarrier(planes.output.texture, RenderTextureLayout::COPY_DEST));
    list.copyTextureRegion(RenderTextureCopyLocation::Subresource(planes.output.texture),
                           RenderTextureCopyLocation::PlacedFootprint(
                               upload.get(), kFormat, images.width, images.height, 1, pitch / sizeof(Pixel), 0));
    const auto record = dispatch.RecordDiffuse(list, common, planes, options);
    const auto after = CountPreparations(device, format);
    const bool released = after == before &&
        (attempt != 1 || (injection.during.allocations > before.allocations &&
                          injection.during.descriptors > before.descriptors));
    if (attempt == 1) {
      std::cout << "preparation allocations " << before.allocations << " -> " << injection.during.allocations
                << " -> " << after.allocations << ", descriptor "
                << (format == RenderShaderFormat::DXIL ? "slots " : "pools ")
                << before.descriptors << " -> " << injection.during.descriptors << " -> " << after.descriptors << '\n';
    }
    if (record || !released) {
      list.end();
      return Fail("failed frame published output or retained prepared resources");
    }

    images.CopyBack(list, FilterImages::Output, *readback);
    images.CopyBack(list, FilterImages::Motion, *readback, slice);
    images.Consume(list, consumer, planes.radiance_hit_distance);
    list.end();
    slot.queue.executeCommandLists(slot.list.get(), slot.fence.get());
    slot.queue.waitForCommandFence(slot.fence.get());
    const std::string label = labels[attempt];
    std::cout << label << " returned no output\n";
    if (!images.Read(pixels, *readback) || !Compare(label + " output sentinel", pixels, expected_output, 0.0f) ||
        !images.Read(pixels, *readback, slice) || !Compare(label + " motion sentinel", pixels, expected_motion, 0.0f) ||
        !images.Read(pixels, *images.readback) || !Compare(label + " input consumer", pixels, expected_raw, 0.0f)) {
      return false;
    }
  }
  return true;
}

struct FilterScore {
  std::array<double, 2> input_error{};
  std::array<double, 2> output_error{};
  std::array<double, 2> output_sum{};
  uint64_t scored_per_patch = 0;

  bool Add(std::vector<Pixel>& pixels, uint32_t frame) {
    if (!std::ranges::all_of(pixels, [](const Pixel& pixel) {
          return std::ranges::all_of(pixel, [](float value) { return std::isfinite(value); });
        })) return Fail("nonfinite filter output");
    if (frame < kScoreStart) return true;
    for (uint32_t patch = 0; patch < 2; ++patch) {
      const uint32_t left = patch == 0 ? 12 : 76;
      const float expected = patch == 0 ? kDark : kBright;
      for (uint32_t y = 12; y < 84; ++y) {
        for (uint32_t x = left; x < left + 40; ++x) {
          const auto raw = LinearSignal(NoisySignal(kFilterWidth, x, y, frame));
          const auto filtered = LinearSignal(pixels[y * kFilterWidth + x]);
          for (size_t c = 0; c < 3; ++c) {
            input_error[patch] += std::abs(raw[c] - expected);
            output_error[patch] += std::abs(filtered[c] - expected);
            output_sum[patch] += filtered[c];
          }
        }
      }
    }
    scored_per_patch += 72 * 40;
    if (frame + 1 != kFilterFrames) return true;
    auto raw = RawPixels(kFilterWidth, kFilterHeight, frame);
    std::ranges::transform(raw, raw.begin(), LinearSignal);
    std::ranges::transform(pixels, pixels.begin(), LinearSignal);
    return WriteImage("filter-raw.ppm", raw.data(), kFilterWidth, kFilterHeight) &&
           WriteImage("filter-denoised.ppm", pixels.data(), kFilterWidth, kFilterHeight);
  }

  bool Passed() const {
    if (scored_per_patch != (kFilterFrames - kScoreStart) * 72 * 40) return false;
    const double samples = 3.0 * scored_per_patch;
    const double step = (output_sum[1] - output_sum[0]) / samples;
    std::cout << "ROI x=[12,52),[76,116) y=[12,84) frames=[24,32) pixels-per-patch=" << scored_per_patch
              << " input MAE=" << input_error[0] / samples << '/' << input_error[1] / samples
              << " output MAE=" << output_error[0] / samples << '/' << output_error[1] / samples
              << " retained step=" << step / (kBright - kDark) << " minimum=" << kMinimumStep << '\n';
    return output_error[0] < input_error[0] && output_error[1] < input_error[1] &&
           step >= kMinimumStep * (kBright - kDark);
  }
};

std::unique_ptr<NrdDispatch> MakeFilter(RenderDevice& device, RenderShaderFormat format, uint16_t w, uint16_t h,
                                        NrdAllocationProbe probe, std::shared_ptr<const void> module = {},
                                        bool dump = false) {
  return NrdDispatch::CreateDiffuse(device, format, kNrd, std::move(module), w, h, {}, probe, &std::cout,
                                    dump ? SaveShader : nullptr);
}

bool FreshFrame(RenderDevice& device, RenderCommandQueue& queue, const Consumer& consumer,
                RenderShaderFormat format, uint16_t w, uint16_t h, uint32_t frame, std::vector<Pixel>& result,
                std::vector<Pixel>* continued = nullptr) {
  const auto probe = AllocationProbe(format);
  auto dispatch = MakeFilter(device, format, w, h, probe);
  FilterSlot slot(queue);
  return dispatch && slot.Init(device, consumer, probe, w, h) &&
         slot.Submit(*dispatch, consumer, frame, true) && slot.Complete(result, "fresh instance", true) &&
         (!continued || (slot.Submit(*dispatch, consumer, frame + 1, false) &&
                         slot.Complete(*continued, "fresh instance continued", true)));
}

bool CheckDiscardedFrames(RenderDevice& device, RenderCommandQueue& queue, const Consumer& consumer,
                           RenderShaderFormat format, NrdAllocationProbe probe) {
  for (const bool drop_reset : {true, false}) {
    auto dispatch = MakeFilter(device, format, kFilterWidth, kFilterHeight, probe);
    FilterSlot slot(queue);
    if (!dispatch || !slot.Init(device, consumer, probe, kFilterWidth, kFilterHeight)) {
      return Fail("allocate discarded-frame fixture");
    }
    if (!drop_reset) {
      std::vector<Pixel> submitted;
      if (!slot.Submit(*dispatch, consumer, 0, true) || !slot.Complete(submitted, "before dropped CONTINUE")) {
        return false;
      }
    }

    auto dropped_list = queue.createCommandList();
    if (!dropped_list) return Fail("allocate discarded list");
    auto common = CommonSettings(kFilterWidth, kFilterHeight);
    common.frameIndex = drop_reset ? 0 : 1;
    common.accumulationMode = drop_reset ? nrd::AccumulationMode::CLEAR_AND_RESTART : nrd::AccumulationMode::CONTINUE;
    dropped_list->begin();
    auto dropped = dispatch->RecordDiffuse(*dropped_list, common, slot.images->Planes(), {slot.images});
    dropped_list->end();
    if (!dropped || !dropped->output().texture) return Fail("record frame to discard");

    ++common.frameIndex;
    common.accumulationMode = nrd::AccumulationMode::CONTINUE;
    slot.list->begin();
    const auto before_drop = dispatch->RecordDiffuse(*slot.list, common, slot.images->Planes());
    slot.list->end();
    if (before_drop) return Fail("CONTINUE accepted while the prior frame awaits submission");
    dropped_list.reset();
    dropped.reset();

    slot.list->begin();
    const auto after_drop = dispatch->RecordDiffuse(*slot.list, common, slot.images->Planes());
    common.accumulationMode = nrd::AccumulationMode::CLEAR_AND_RESTART;
    const auto reset_after_drop = dispatch->RecordDiffuse(*slot.list, common, slot.images->Planes());
    slot.list->end();
    if (after_drop || reset_after_drop) return Fail("recording accepted after a discarded frame");
    std::cout << "dropped " << (drop_reset ? "CLEAR_AND_RESTART" : "CONTINUE")
              << " refused next CONTINUE and same-instance reset\n";
  }
  return true;
}

struct HistoryReading {
  double dark_luma = 0;
  double bright_history = 0;
};

HistoryReading ReadHistory(const std::vector<Pixel>& pixels) {
  HistoryReading result;
  constexpr double scale = 1.0 / (72 * 40);
  for (uint32_t y = 12; y < 84; ++y) {
    for (uint32_t x = 12; x < 52; ++x) {
      const auto& dark = pixels[y * kFilterWidth + x];
      const auto& bright = pixels[y * kFilterWidth + x + 64];
      result.dark_luma += dark[0] * scale;
      result.bright_history += bright[3] * scale;
    }
  }
  return result;
}

bool CheckHistoryResponse(RenderDevice& device, RenderCommandQueue& queue, const Consumer& consumer,
                          RenderShaderFormat format, NrdAllocationProbe probe) {
  // Report history length in the alpha channel for this probe only.
  nrd::ReblurSettings settings;
  settings.returnHistoryLengthInsteadOfOcclusion = true;
  auto dispatch = NrdDispatch::CreateDiffuse(device, format, kNrd, {}, kFilterWidth, kFilterHeight,
                                             settings, probe, &std::cout);
  FilterSlot slot(queue);
  if (!dispatch || !slot.Init(device, consumer, probe, kFilterWidth, kFilterHeight)) {
    return Fail("allocate history-response fixture");
  }
  constexpr uint32_t change_frame = 12;
  // Leave more than two 30-frame history windows after the lighting change.
  constexpr uint32_t history_frames = 80;
  constexpr float changed_dark = 0.45f;
  constexpr double luma_tolerance = 0.02;
  constexpr double minimum_history_gain = 2.0;
  HistoryReading initial, before_change, converged;
  std::vector<Pixel> pixels;
  for (uint32_t frame = 0; frame < history_frames; ++frame) {
    const float dark = frame < change_frame ? kDark : changed_dark;
    if (!slot.Submit(*dispatch, consumer, frame, frame == 0, dark) ||
        !slot.Complete(pixels, "history response")) return false;
    if (frame == 0) initial = ReadHistory(pixels);
    if (frame + 1 == change_frame) before_change = ReadHistory(pixels);
    if (frame + 1 == history_frames) converged = ReadHistory(pixels);
  }
  if (!slot.Submit(*dispatch, consumer, history_frames, true, changed_dark) ||
      !slot.Complete(pixels, "history response reset")) return false;
  const auto reset = ReadHistory(pixels);
  std::cout << "history response dark input " << kDark << " -> " << changed_dark << " at frame " << change_frame
            << ", measured before=" << before_change.dark_luma << " converged=" << converged.dark_luma
            << " at frame " << history_frames - 1 << " tolerance=" << luma_tolerance << '\n';
  std::cout << "bright patch history length in frames: initial=" << initial.bright_history
            << " before-change=" << before_change.bright_history << " late=" << converged.bright_history
            << " after-clear=" << reset.bright_history << " minimum gain=" << minimum_history_gain << '\n';
  return (std::abs(before_change.dark_luma - kDark) < luma_tolerance &&
          std::abs(converged.dark_luma - changed_dark) < luma_tolerance &&
          before_change.bright_history > initial.bright_history + minimum_history_gain &&
          converged.bright_history > reset.bright_history + minimum_history_gain &&
          std::abs(initial.bright_history - reset.bright_history) < 0.5) ||
         Fail("filter history response and clear");
}

bool RunFilter(RenderDevice& device, RenderShaderFormat format, std::vector<Pixel>& resized_result) {
  shader_extension = format == RenderShaderFormat::DXIL ? "dxil" : "spv";
  const auto probe = AllocationProbe(format);
  auto queue = device.createCommandQueue(RenderCommandListType::DIRECT);
  Consumer consumer;
  if (!queue || !consumer.Init(device, format)) return Fail("filter queue and following consumer");
  if (!CheckDiscardedFrames(device, *queue, consumer, format, probe)) return false;

  // The linked fixture uses a counted lease to observe the lifetime an owning
  // module resolver would have. The import itself stays loaded by the process.
  auto module = std::make_shared<int>(0);
  const std::weak_ptr<int> old_module = module;
  auto dispatch = MakeFilter(device, format, kFilterWidth, kFilterHeight, probe, module, true);
  module.reset();
  FilterSlot first(*queue), second(*queue);
  if (!dispatch || !first.Init(device, consumer, probe, kFilterWidth, kFilterHeight) ||
      !second.Init(device, consumer, probe, kFilterWidth, kFilterHeight)) return Fail("filter slots");
  std::cout << "REBLUR_DIFFUSE frames=" << kFilterFrames << " seed=" << kSeed
            << " dimensions=" << kFilterWidth << 'x' << kFilterHeight << " depth=6/16 radiance=" << kDark
            << '/' << kBright << " noise amplitude=" << kNoise << " paired signed samples"
            << " roughness=1 normal=(0,0,-1) normalized-hit-distance=0.5\n";
  std::cout << "timestamps cover NRD pass barriers and dispatch. Fixture upload, consumer and readback are outside the interval.\n";
  std::cout << "timestamps on the fixture adapter are quantized in roughly 1024 ns steps\n";
  FilterScore score;
  std::vector<Pixel> pixels;
  std::array<std::vector<Pixel>, 2> gated;
  auto harvest = [&](FilterSlot& slot) {
    if (!slot.Complete(pixels, "filter", slot.index == 0 || slot.index == kFilterFrames - 1)) return false;
    if (slot.index < gated.size()) gated[slot.index] = pixels;
    return score.Add(pixels, slot.index);
  };
  {
    SubmissionGate gate;
    if (!gate.Init(device, *queue, format) ||
        !first.Submit(*dispatch, consumer, 0, true) ||
        !second.Submit(*dispatch, consumer, 1, false) ||
        !gate.Pending(*first.fence) || !gate.Pending(*second.fence)) return Fail("two outstanding filter submissions");
    std::cout << "two outstanding filter submissions with distinct slots and unsignaled GPU fences\n";
    if (!first.recorded->same_layout_writes() || !LogBytes("first reset frame", first) ||
        !gate.Release() || !harvest(first)) return Fail("first filter submission");
    for (uint32_t frame = 2; frame < kFilterFrames; ++frame) {
      auto& slot = frame % 2 ? second : first;
      if ((slot.pending && !harvest(slot)) || !slot.Submit(*dispatch, consumer, frame, false)) {
        return Fail("in-flight filter sequence");
      }
    }
    if (!harvest(first) || !harvest(second) || !score.Passed()) return Fail("filter score");
  }

  std::vector<Pixel> fresh, fresh_next;
  if (!FreshFrame(device, *queue, consumer, format, kFilterWidth, kFilterHeight, 0, fresh, &fresh_next) ||
      !Compare("outstanding first frame versus serialized", gated[0], fresh, 1e-6f) ||
      !Compare("outstanding second frame versus serialized", gated[1], fresh_next, 1e-6f)) return false;

  if (!CheckFailures(device, format, first, *dispatch, consumer)) return false;

  std::vector<Pixel> reset_result;
  if (!first.Submit(*dispatch, consumer, kFilterFrames, true) || !first.Complete(reset_result, "retry reset", true) ||
      !FreshFrame(device, *queue, consumer, format, kFilterWidth, kFilterHeight, kFilterFrames, fresh, &fresh_next) ||
      !Compare("retry CLEAR_AND_RESTART versus fresh", reset_result, fresh, 1e-6f)) return false;

  second.images.reset();
  FilterSlot resized(*queue);
  {
    SubmissionGate gate;
    if (!gate.Init(device, *queue, format) ||
        !first.Submit(*dispatch, consumer, kFilterFrames + 1, false) ||
        !gate.Pending(*first.fence)) return Fail("gate old frame for resize");
    auto replacement = MakeFilter(device, format, kResizedWidth, kResizedHeight, probe);
    if (!replacement || !resized.Init(device, consumer, probe, kResizedWidth, kResizedHeight) ||
        !resized.Submit(*replacement, consumer, 0, true)) return Fail("resized filter submission");
    dispatch.reset();
    first.images.reset();
    replacement.reset();
    resized.images.reset();
    if (old_module.expired() || first.external.expired() || resized.external.expired() ||
        !gate.Pending(*first.fence) || !gate.Pending(*resized.fence)) return Fail("resize retired too early");
    if (!LogBytes("resize old in flight", first) || !LogBytes("resize new in flight", resized)) return false;
    std::cout << "resize " << kFilterWidth << 'x' << kFilterHeight << " -> " << kResizedWidth << 'x' << kResizedHeight
              << " overlap allocated=" << AllocatedBytes(first) + AllocatedBytes(resized)
              << " both plane owners and the old module lease remain live with both fences unsignaled\n";
    if (!gate.Release() || !first.Complete(pixels, "old after resize", true) ||
        !Compare("outstanding old frame across resize versus serialized", pixels, fresh_next, 1e-6f) ||
        !old_module.expired() ||
        !first.external.expired() || !resized.Complete(resized_result, "resize reset", true) ||
        !resized.external.expired()) return Fail("retire resize frames at their fences");
    std::cout << "old plane owner and module lease expired after old fence. New plane owner expired after new fence.\n";
  }
  return CheckHistoryResponse(device, *queue, consumer, format, probe);
}

bool CheckRecreatedFilter(RenderDevice& device, RenderShaderFormat format, const std::vector<Pixel>& resized) {
  auto queue = device.createCommandQueue(RenderCommandListType::DIRECT);
  Consumer consumer;
  std::vector<Pixel> fresh;
  return queue && consumer.Init(device, format) &&
         FreshFrame(device, *queue, consumer, format, kResizedWidth, kResizedHeight, 0, fresh) &&
         Compare("resize versus fresh instance on recreated device", resized, fresh, 1e-6f);
}

struct ReplayFrame {
  std::array<float, 16> view, projection, old_view, old_projection;
  std::array<float, 2> jitter, old_jitter;
  float milliseconds, range;
};
static_assert(sizeof(ReplayFrame) == 70 * sizeof(float));

bool ReadReplayPlanes(std::istream& input, const FilterImages& slot, uint16_t width, uint16_t height,
                      std::vector<Pixel>* raw, std::vector<float>* depth = nullptr) {
  auto* bytes = static_cast<char*>(slot.upload->map());
  if (!bytes) return false;
  if (raw) raw->resize(size_t(width) * height);
  if (depth) depth->resize(size_t(width) * height);
  for (size_t plane = 0; plane < slot.offsets.size() && input; ++plane) {
    const size_t row_bytes = size_t(width) * RenderFormatSize(slot.formats[plane]);
    for (size_t y = 0; y < height; ++y) {
      auto* row = bytes + slot.offsets[plane] + y * slot.pitches[plane];
      if (!input.read(row, std::streamsize(row_bytes))) break;
      if (slot.width != width) std::memset(row + row_bytes, 0, slot.pitches[plane] - row_bytes);
      if (raw && plane == FilterImages::Raw) std::memcpy(raw->data() + y * width, row, row_bytes);
      if (depth && plane == FilterImages::Depth) std::memcpy(depth->data() + y * width, row, row_bytes);
    }
  }
  slot.upload->unmap();
  return bool(input);
}

bool ReadReplayHeader(std::istream& input, std::array<uint32_t, 4>& header) {
  static_assert(std::endian::native == std::endian::little);
  std::array<char, 8> magic{};
  input.read(magic.data(), magic.size());
  input.read(reinterpret_cast<char*>(header.data()), sizeof(header));
  const auto [width, height, frames, stationary] = header;
  if (!input || std::string_view(magic.data(), magic.size()) != "BRGUIDE1" ||
      width < 16 || height < 16 || width > 4096 || height > 4096 || frames < 16 || frames > 63 || stationary > 1) {
    return false;
  }
  return true;
}

nrd::CommonSettings ReplayCommon(const ReplayFrame& frame, uint16_t width, uint16_t height) {
  auto common = CommonSettings(width, height);
  std::ranges::copy(frame.view, common.worldToViewMatrix);
  std::ranges::copy(frame.old_view, common.worldToViewMatrixPrev);
  std::ranges::copy(frame.projection, common.viewToClipMatrix);
  std::ranges::copy(frame.old_projection, common.viewToClipMatrixPrev);
  std::ranges::copy(frame.jitter, common.cameraJitter);
  std::ranges::copy(frame.old_jitter, common.cameraJitterPrev);
  common.motionVectorScale[2] = 1.0f;
  common.denoisingRange = frame.range;
  common.timeDeltaBetweenFrames = frame.milliseconds;
  return common;
}

bool RunReplay(RenderDevice& device, RenderShaderFormat format, const char* path) {
  std::ifstream input(path, std::ios::binary);
  std::array<uint32_t, 4> header{};
  if (!ReadReplayHeader(input, header)) return Fail("read bounce guide replay header");
  const auto [width, height, frames, stationary] = header;

  auto queue = device.createCommandQueue(RenderCommandListType::DIRECT);
  if (!queue) return Fail("create replay queue");
  Consumer consumer;
  const auto probe = AllocationProbe(format);
  nrd::ReblurSettings settings;
  settings.maxAccumulatedFrameNum = frames;
  settings.returnHistoryLengthInsteadOfOcclusion = true;
  auto dispatch = NrdDispatch::CreateDiffuse(device, format, kNrd, {}, uint16_t(width), uint16_t(height), settings, probe);
  FilterSlot slot(*queue);
  if (!dispatch || !consumer.Init(device, format) ||
      !slot.Init(device, consumer, probe, uint16_t(width), uint16_t(height))) return Fail("create replay resources");
  std::cout << "bounce guide replay size=" << width << 'x' << height << " frames=" << frames
            << " stationary=" << stationary << '\n';

  std::vector<Pixel> pixels, raw;
  std::vector<uint8_t> probes(size_t(width) * height);
  size_t new_total = 0, new_zero = 0;
  bool passed = true;
  const auto submit = [&](const nrd::CommonSettings& common) {
    slot.list->begin();
    slot.images->Upload(*slot.list);
    slot.recorded = dispatch->RecordDiffuse(*slot.list, common, slot.images->Planes(), {slot.images, false});
    if (!slot.recorded) {
      slot.list->end();
      return Fail("record bounce guide replay");
    }
    slot.images->Consume(*slot.list, consumer, slot.recorded->output());
    slot.list->end();
    queue->executeCommandLists(slot.list.get(), slot.fence.get());
    slot.recorded->MarkSubmitted();
    slot.pending = true;
    queue->waitForCommandFence(slot.fence.get());
    slot.pending = false;
    slot.recorded.reset();
    return true;
  };
  for (uint32_t index = 0; index < frames; ++index) {
    const bool late = index + 1 == frames;
    ReplayFrame frame{};
    input.read(reinterpret_cast<char*>(&frame), sizeof(frame));
    if (!input || !ReadReplayPlanes(input, *slot.images, width, height, late ? &raw : nullptr) ||
        !input.read(reinterpret_cast<char*>(probes.data()), std::streamsize(probes.size()))) {
      return Fail("read bounce guide replay frame");
    }
    auto common = ReplayCommon(frame, width, height);
    if (!index) {
      // REBLUR caps the stored history at zero on the reset dispatch. Seed
      // the resources with the first image before counting the captured sequence.
      common.frameIndex = 0;
      common.accumulationMode = nrd::AccumulationMode::CLEAR_AND_RESTART;
      if (!submit(common)) return false;
      std::cout << "bounce replay bootstrapped with CLEAR_AND_RESTART\n";
    }
    common.frameIndex = index + 1;
    common.accumulationMode = nrd::AccumulationMode::CONTINUE;
    if (!submit(common)) return false;
    if (!slot.images->Read(pixels, *slot.images->readback)) return Fail("read bounce guide replay output");

    size_t still = 0, full = 0, newly_visible = 0, zero = 0;
    float largest = 0.0f;
    constexpr float kHistoryTolerance = 0.1f;
    for (size_t i = 0; i < pixels.size(); ++i) {
      const float history = pixels[i][3];
      if (!std::isfinite(history)) return Fail("nonfinite replay history length");
      if (probes[i] & 1) {
        ++still;
        full += std::abs(history - float(index)) <= kHistoryTolerance;
        largest = std::max(largest, history);
      }
      if (probes[i] & 2) {
        ++newly_visible;
        zero += std::abs(history) <= kHistoryTolerance;
      }
    }
    new_total += newly_visible;
    new_zero += zero;
    passed &= still >= 32 && full * 2 > still;
    std::cout << "bounce replay frame=" << index << " full history=" << full << '/' << still
              << " expected=" << index << " largest=" << largest << " new zero=" << zero << '/' << newly_visible << '\n';
  }
  const auto display = [](const Pixel& value) {
    auto color = LinearSignal(value);
    for (size_t i = 0; i < 3; ++i) color[i] = std::pow(color[i], 1.0f / 2.2f);
    return color;
  };
  std::ranges::transform(raw, raw.begin(), display);
  std::ranges::transform(pixels, pixels.begin(), display);
  if (input.peek() != std::char_traits<char>::eof() ||
      !WriteImage("bounce-replay-raw.ppm", raw.data(), uint16_t(width), uint16_t(height)) ||
      !WriteImage("bounce-replay-filtered.ppm", pixels.data(), uint16_t(width), uint16_t(height))) {
    return Fail("finish bounce guide replay");
  }
  std::cout << "bounce replay newly uncovered zero history=" << new_zero << '/' << new_total << '\n';
  return (passed && (stationary || (new_total >= 16 && new_zero * 2 > new_total))) || Fail("bounce guide replay history");
}

namespace history = mcla::gpu::denoiser_history;

bool RecordHistory(FilterSlot& slot, NrdDispatch& dispatch, const nrd::CommonSettings& common) {
  slot.index = common.frameIndex;
  slot.list->begin();
  slot.images->Upload(*slot.list);
  const auto planes = slot.images->Planes();
  slot.recorded = dispatch.RecordDiffuse(*slot.list, common, planes, {slot.images, true});
  if (slot.recorded && slot.recorded->output().texture == planes.output.texture) return true;
  slot.list->end();
  return Fail("record history replay");
}

void ExecuteHistory(FilterSlot& slot, const Consumer& consumer, const nrd::CommonSettings& common, uint32_t output_x) {
  if (output_x) {
    // The local library uses zero-based images. Move the result within the
    // caller's destination so the origin change still exercises a real copy.
    auto& list = *slot.list;
    auto* source = slot.recorded->output().texture;
    auto* destination = slot.images->images[FilterImages::Consumed].texture.get();
    const RenderTextureBarrier barriers[] = {
        {source, RenderTextureLayout::COPY_SOURCE}, {destination, RenderTextureLayout::COPY_DEST}};
    list.barriers(RenderBarrierStage::COPY, barriers, 2);
    const RenderBox rect(0, 0, common.rectSize[0], common.rectSize[1]);
    list.copyTextureRegion(RenderTextureCopyLocation::Subresource(destination),
                           RenderTextureCopyLocation::Subresource(source), output_x, 0, 0, &rect);
    slot.images->CopyBack(list, FilterImages::Consumed, *slot.images->readback);
  } else {
    slot.images->Consume(*slot.list, consumer, slot.recorded->output());
  }
  slot.list->end();
  slot.queue.executeCommandLists(slot.list.get(), slot.fence.get());
  slot.recorded->MarkSubmitted();
  slot.pending = true;
}

bool FreshHistoryFrame(RenderDevice& device, RenderCommandQueue& queue, const Consumer& consumer,
                       RenderShaderFormat format, const nrd::ReblurSettings& settings,
                       nrd::CommonSettings common, std::istream& input, std::streampos planes,
                       uint32_t output_x, std::vector<Pixel>& pixels) {
  const auto probe = AllocationProbe(format);
  const auto [w, h] = common.resourceSize;
  auto dispatch = NrdDispatch::CreateDiffuse(device, format, kNrd, {}, w, h, settings, probe);
  FilterSlot slot(queue);
  if (!dispatch || !slot.Init(device, consumer, probe, w, h)) return Fail("fresh history control resources");
  const auto next_frame = input.tellg();
  input.seekg(planes);
  if (!ReadReplayPlanes(input, *slot.images, common.rectSize[0], common.rectSize[1], nullptr)) return false;
  input.seekg(next_frame);
  common.accumulationMode = nrd::AccumulationMode::CLEAR_AND_RESTART;
  if (!input || !RecordHistory(slot, *dispatch, common)) return false;
  ExecuteHistory(slot, consumer, common, output_x);
  return slot.Complete(pixels, "fresh history control");
}

size_t ReplayOutputIndex(size_t i, const nrd::CommonSettings& common, uint32_t output_x) {
  const size_t width = common.rectSize[0];
  return i / width * common.resourceSize[0] + i % width + output_x;
}

bool CheckReplayHistory(std::string_view label, const nrd::CommonSettings& common,
                        const std::vector<Pixel>& pixels, const std::vector<float>& depth,
                        const std::vector<uint8_t>& probes, uint32_t output_x, bool reset) {
  size_t receivers = 0, agreed = 0;
  float max_age = 0.0f;
  for (size_t i = 0; i < depth.size(); ++i) {
    if (!(depth[i] > 0 && depth[i] < common.denoisingRange) || (!reset && !(probes[i] & 1))) continue;
    const auto age = pixels[ReplayOutputIndex(i, common, output_x)][3];
    if (!std::isfinite(age)) return Fail("finite history age");
    ++receivers;
    agreed += reset ? std::abs(age) <= 0.1f : age >= 2.9f;
    max_age = std::max(max_age, age);
  }
  std::cout << label << " " << (reset ? "zero age=" : "age >= 2.9=") << agreed << '/' << receivers
            << " maximum=" << max_age << '\n';
  return (receivers >= 32 && (reset ? agreed == receivers : agreed * 2 > receivers)) ||
      Fail("replay history ages");
}

bool CompareFreshHistory(const nrd::CommonSettings& common, const std::vector<Pixel>& pixels,
                         const std::vector<Pixel>& fresh, const std::vector<float>& depth, uint32_t output_x) {
  Pixel max_error{};
  size_t receivers = 0, different_rgb = 0, different_age = 0;
  for (size_t i = 0; i < depth.size(); ++i) {
    if (!(depth[i] > 0 && depth[i] < common.denoisingRange)) continue;
    ++receivers;
    const auto index = ReplayOutputIndex(i, common, output_x);
    Pixel error{};
    for (size_t channel = 0; channel < 4; ++channel) {
      error[channel] = std::abs(pixels[index][channel] - fresh[index][channel]);
      if (!std::isfinite(error[channel])) return Fail("finite fresh history difference");
      max_error[channel] = std::max(max_error[channel], error[channel]);
    }
    different_rgb += std::max({error[0], error[1], error[2]}) > 1e-6f;
    different_age += error[3] > 1e-6f;
  }
  std::cout << "frame=" << common.frameIndex << " fresh control receivers=" << receivers
            << " different RGB=" << different_rgb << " max RGB error=" << std::max({max_error[0], max_error[1], max_error[2]})
            << " different age=" << different_age << " max age error=" << max_error[3] << '\n';
  return (receivers >= 32 && !different_rgb && !different_age) || Fail("history restart differs from fresh control");
}

bool WriteHistoryCrop(std::string_view label, const nrd::CommonSettings& common,
                      const std::vector<Pixel>& pixels, const std::vector<float>& depth, uint32_t output_x) {
  const uint16_t width = common.rectSize[0] / 2, height = common.rectSize[1] / 2;
  const uint16_t left = common.rectSize[0] / 8, top = common.rectSize[1] / 6;
  std::vector<Pixel> crop(size_t(width) * height);
  for (uint16_t y = 0; y < height; ++y) {
    for (uint16_t x = 0; x < width; ++x) {
      const size_t i = size_t(top + y) * common.rectSize[0] + left + x;
      if (!(depth[i] > 0 && depth[i] < common.denoisingRange)) continue;
      auto color = LinearSignal(pixels[ReplayOutputIndex(i, common, output_x)]);
      for (size_t channel = 0; channel < 3; ++channel) color[channel] = std::pow(color[channel], 1.0f / 2.2f);
      crop[size_t(y) * width + x] = color;
    }
  }
  return WriteImage("bounce-history-" + std::string(label) + ".ppm", crop.data(), width, height);
}

bool RunHistory(RenderDevice& device, RenderShaderFormat format, const char* path) {
  using history::Cause;
  using history::Mode;
  struct Step {
    std::string_view label;
    Mode mode;
    Cause primary;
    int prior;
    uint32_t generation;
  };
  constexpr Step steps[] = {
      {"first", Mode::kClearAndRestart, Cause::kFirstUse, -1, 1},
      {"pan", Mode::kContinue, Cause::kNone, 0, 1},
      {"pan", Mode::kContinue, Cause::kNone, 1, 1},
      {"pan", Mode::kContinue, Cause::kNone, 2, 1},
      {"pan", Mode::kContinue, Cause::kNone, 3, 1},
      {"cut", Mode::kRestart, Cause::kRequestedCut, 4, 1},
      {"after-cut", Mode::kContinue, Cause::kNone, 5, 1},
      {"teleport", Mode::kRestart, Cause::kTeleport, 6, 1},
      {"after-teleport", Mode::kContinue, Cause::kNone, 7, 1},
      {"guide-gap", Mode::kSkip, Cause::kMissingGuides, 8, 1},
      {"resumed", Mode::kRestart, Cause::kMissingGuides, 8, 1},
      {"drop", Mode::kContinue, Cause::kNone, 10, 1},
      {"replacement", Mode::kClearAndRestart, Cause::kDiscarded, 10, 2},
      {"origin", Mode::kClearAndRestart, Cause::kOrigin, 12, 2},
      {"batch", Mode::kContinue, Cause::kNone, 13, 2},
      {"resize", Mode::kClearAndRestart, Cause::kGrid, 14, 3},
  };
  std::ifstream input(path, std::ios::binary);
  std::array<uint32_t, 4> header{};
  if (!ReadReplayHeader(input, header) || header[2] != std::size(steps) || header[3]) {
    return Fail("history needs a 16-frame moving bounce guide stream");
  }
  const uint16_t width = uint16_t(header[0]), height = uint16_t(header[1]);
  constexpr uint16_t origin = 8;
  const size_t count = size_t(width) * height;
  auto queue = device.createCommandQueue(RenderCommandListType::DIRECT);
  Consumer consumer;
  if (!queue || !consumer.Init(device, format)) return Fail("history replay queue and consumer");
  const auto probe = AllocationProbe(format);
  nrd::ReblurSettings settings;
  settings.maxAccumulatedFrameNum = std::size(steps);
  settings.returnHistoryLengthInsteadOfOcclusion = true;
  history::Stream stream({1, 0});
  std::unique_ptr<NrdDispatch> dispatch;
  std::unique_ptr<FilterSlot> slot, retiring;
  std::weak_ptr<const void> instance, retiring_instance;
  SubmissionGate gate;  // Signal it before either slot can wait during destruction.
  uint32_t generation = 0;
  std::vector<Pixel> pixels, fresh;
  std::vector<float> depth;
  std::vector<uint8_t> probes(count);
  std::array<float, 16> initial_view{};
  bool matched = true;

  for (uint32_t i = 0; i < std::size(steps); ++i) {
    const auto& step = steps[i];
    const bool drop = step.label == "drop";
    const bool batch = step.label == "batch";
    history::FrameFacts facts;
    facts.id = i;
    facts.config.resource_size = {uint32_t(width + (step.label == "resize" ? 2 * origin : origin)), height};
    facts.config.rect_size = {width, height};
    facts.config.output_origin[0] = i >= 13 ? origin : 0;
    if (step.label == "cut") facts.invalidations = Cause::kRequestedCut;
    if (step.label == "teleport") facts.invalidations = Cause::kTeleport;
    if (step.label == "guide-gap") facts.availability = history::Availability::kMissingGuides;

    const auto decision = stream.Prepare(facts);
    const auto expected_prior = step.prior < 0 ? std::nullopt : std::optional(uint64_t(step.prior));
    std::cout << "history frame=" << i << " event=" << step.label << " expected=" << Name(step.primary)
              << '/' << Name(step.mode) << " actual=" << Name(decision.primary) << '/' << Name(decision.mode)
              << " causes=" << Describe(decision.causes) << " prior=" << step.prior << '/'
              << (decision.last_submitted ? std::to_string(*decision.last_submitted) : "none")
              << " generation=" << generation + decision.new_instance << '/' << step.generation
              << " awaiting-acknowledgement=" << decision.awaiting_acknowledgement << '\n';
    if (decision.mode != step.mode || decision.primary != step.primary || decision.last_submitted != expected_prior ||
        generation + decision.new_instance != step.generation) return Fail("history policy does not match replay schedule");

    const auto accumulation = mcla::gpu::NrdAccumulationModeFor(nrd::Denoiser::REBLUR_DIFFUSE, decision.mode);
    if (decision.mode == Mode::kSkip) {
      constexpr size_t bytes_per_pixel = 2 * sizeof(Pixel) + sizeof(uint32_t) + sizeof(float) + sizeof(uint8_t);
      input.seekg(std::streamoff(sizeof(ReplayFrame) + count * bytes_per_pixel), std::ios::cur);
      if (accumulation || !input || stream.last_submitted() != expected_prior) return Fail("skip changed accepted history");
      std::cout << "history frame=" << i << " recorded=0 submitted=0 published=0\n";
      continue;
    }
    const auto expected_accumulation = step.mode == Mode::kContinue ? nrd::AccumulationMode::CONTINUE
                                                                  : nrd::AccumulationMode::CLEAR_AND_RESTART;
    if (accumulation != expected_accumulation) return Fail("REBLUR accumulation mode does not match history decision");

    if (decision.new_instance) {
      if (slot && slot->pending) {
        retiring = std::move(slot);
        retiring->images.reset();
        retiring_instance = instance;
      }
      const auto w = uint16_t(facts.config.resource_size[0]);
      auto lease = std::make_shared<int>(++generation);
      instance = lease;
      dispatch = NrdDispatch::CreateDiffuse(device, format, kNrd, lease, w, height, settings, probe);
      slot = std::make_unique<FilterSlot>(*queue);
      if (!dispatch || !slot->Init(device, consumer, probe, w, height)) return Fail("history replay allocation");
    }

    ReplayFrame frame{};
    input.read(reinterpret_cast<char*>(&frame), sizeof(frame));
    const auto planes = input.tellg();
    if (!input || !ReadReplayPlanes(input, *slot->images, width, height, nullptr, &depth) ||
        !input.read(reinterpret_cast<char*>(probes.data()), std::streamsize(count))) return Fail("history replay frame");
    if (i == 0) initial_view = frame.view;
    // The later segment describes the same local surfaces 512 m away in world X.
    const auto shift = [](auto& view) {
      for (size_t row = 0; row < 3; ++row) view[12 + row] -= 512.0f * view[row];
    };
    if (i >= 7) shift(frame.view);
    if (i > 7) shift(frame.old_view);
    auto common = ReplayCommon(frame, slot->images->width, height);
    common.rectSize[0] = common.rectSizePrev[0] = width;
    const uint32_t output_x = facts.config.output_origin[0];
    common.frameIndex = i;
    common.accumulationMode = *accumulation;
    const bool clear = common.accumulationMode == nrd::AccumulationMode::CLEAR_AND_RESTART;
    if (batch && !gate.Init(device, *queue, format)) return Fail("history resize gate");
    if (!RecordHistory(*slot, *dispatch, common)) return false;

    if (drop) {
      const auto discarded_images = slot->external;
      slot->list.reset();
      slot->recorded.reset();
      slot.reset();
      dispatch.reset();
      if (!stream.Complete(decision, history::Completion::kDiscarded) ||
          stream.last_submitted() != expected_prior || !discarded_images.expired() || !instance.expired()) {
        return Fail("discard kept a provisional history");
      }
      std::cout << "history frame=" << i << " recorded=1 submitted=0 published=0\n";
      continue;
    }

    // Acknowledge the list that actually executed. The batch can remain in flight
    // while the caller begins the next frame and replaces this instance.
    ExecuteHistory(*slot, consumer, common, output_x);
    if (!stream.Complete(decision, history::Completion::kSubmitted) ||
        stream.last_submitted() != i) return Fail("history submission acknowledgement");
    std::cout << "history frame=" << i << " recorded=1 submitted=1 published=1 output-x=" << output_x
              << " nrd=" << (clear ? "CLEAR_AND_RESTART" : "CONTINUE")
              << (batch ? " batch in flight before resize" : "") << '\n';
    if (batch) continue;

    if (retiring) {
      if (!gate.Pending(*retiring->fence) || !gate.Pending(*slot->fence) ||
          retiring->external.expired() || retiring_instance.expired()) return Fail("resize with work in flight");
      std::cout << "resize kept old planes and instance lease alive with both fences unsignaled\n";
      if (!gate.Release() || !retiring->Complete(fresh, "old frame after resize") ||
          !retiring->external.expired() || !retiring_instance.expired()) return Fail("retire old history at fence");
      retiring.reset();
      std::cout << "old planes and instance lease released after their fence\n";
    }
    if (!slot->Complete(pixels, "history readback")) return false;
    const bool reset = decision.mode != Mode::kContinue;
    if (reset) matched &= CheckReplayHistory(step.label, common, pixels, depth, probes, output_x, true);
    if (i == 4) {
      float turn = 0.0f;
      for (size_t j = 0; j < 12; ++j) turn += std::abs(frame.view[j] - initial_view[j]);
      if (turn < 0.01f || !CheckReplayHistory(step.label, common, pixels, depth, probes, output_x, false) ||
          !WriteHistoryCrop(step.label, common, pixels, depth, output_x)) return Fail("continuous pan history crop");
    }
    if ((step.label == "cut" || step.label == "resumed") &&
        !WriteHistoryCrop(step.label, common, pixels, depth, output_x)) {
      return Fail("write reset crop");
    }
    if (reset && i != 0) {
      if (!FreshHistoryFrame(device, *queue, consumer, format, settings, common, input, planes, output_x, fresh)) return false;
      matched &= CompareFreshHistory(common, pixels, fresh, depth, output_x);
      if (step.label == "resumed" && !WriteHistoryCrop("fresh", common, fresh, depth, output_x)) return Fail("write fresh crop");
    }
  }
  if (input.peek() != std::char_traits<char>::eof()) return Fail("history replay trailing data");
  return matched;
}

bool RunDiffuseSh(RenderDevice& device, RenderShaderFormat format) {
  constexpr uint16_t width = kFilterWidth, height = kFilterHeight;
  auto occlusion = NrdDispatch::CreateOcclusion(device, format, kNrd, {}, width, height, {}, &std::cout);
  if (!occlusion) return Fail("create diffuse occlusion instance and texture pools");
  auto queue = device.createCommandQueue(RenderCommandListType::DIRECT);
  auto dispatch = NrdDispatch::CreateDiffuse(device, format, kNrd, {}, width, height, {}, {}, &std::cout,
                                             nullptr, true);
  if (!queue || !dispatch) return Fail("create diffuse SH instance");
  Consumer consumer;
  FilterSlot slot(*queue);
  Image direction, output_direction;
  const auto probe = AllocationProbe(format);
  if (!consumer.Init(device, format) || !slot.Init(device, consumer, probe, width, height) ||
      !direction.Init(device, kStorage, width, height) || !output_direction.Init(device, kStorage, width, height))
    return Fail("create diffuse SH images");
  const auto pitch = slot.images->pitches[FilterImages::Raw];
  auto upload = device.createBuffer(RenderBufferDesc::UploadBuffer(pitch * height));
  if (!slot.images->Fill(0)) return Fail("fill diffuse SH inputs");
  auto* data = upload ? static_cast<std::byte*>(upload->map()) : nullptr;
  if (!data) return Fail("map diffuse SH coefficient upload");
  constexpr Pixel coefficient{0.25f, 0.0f, -0.25f, 0.0f};
  for (uint32_t y = 0; y < height; ++y)
    for (uint32_t x = 0; x < width; ++x)
      std::memcpy(data + y * pitch + x * sizeof(Pixel), &coefficient, sizeof(Pixel));
  upload->unmap();

  auto& list = *slot.list;
  list.begin();
  slot.images->Upload(list);
  list.barriers(RenderBarrierStage::COPY, RenderTextureBarrier(direction.texture.get(), RenderTextureLayout::COPY_DEST));
  const auto footprint = [&](RenderBuffer& buffer) {
    return RenderTextureCopyLocation::PlacedFootprint(&buffer, kFormat, width, height, 1, pitch / sizeof(Pixel), 0);
  };
  list.copyTextureRegion(RenderTextureCopyLocation::Subresource(direction.texture.get()), footprint(*upload));
  auto common = CommonSettings(width, height);
  common.accumulationMode = nrd::AccumulationMode::CLEAR_AND_RESTART;
  auto planes = slot.images->Planes();
  const bool refused_incomplete = !dispatch->RecordDiffuse(list, common, planes);
  planes.direction = direction.Plane();
  planes.output_direction = planes.output;
  const bool refused_alias = !dispatch->RecordDiffuse(list, common, planes);
  planes.output_direction = output_direction.Plane();
  slot.recorded = dispatch->RecordDiffuse(list, common, planes, {slot.images, true});
  if (refused_incomplete && refused_alias && slot.recorded && slot.recorded->output().texture == planes.output.texture) {
    list.barriers(RenderBarrierStage::COPY, RenderTextureBarrier(output_direction.texture.get(),
                                                                 RenderTextureLayout::COPY_SOURCE));
    list.copyTextureRegion(footprint(*slot.images->readback),
                           RenderTextureCopyLocation::Subresource(output_direction.texture.get()));
    list.end();
    queue->executeCommandLists(&list, slot.fence.get());
    slot.recorded->MarkSubmitted();
    slot.pending = true;
    std::vector<Pixel> pixels;
    if (!slot.Complete(pixels, "diffuse SH")) return false;
    const auto& middle = pixels[size_t(height / 2) * width + width / 4];
    std::cout << "diffuse SH directional coefficient x=" << middle[0] << " z=" << middle[2] << '\n';
    return (std::isfinite(middle[0]) && std::isfinite(middle[2]) && middle[0] > 0.01f && middle[2] < -0.01f) ||
           Fail("diffuse SH direction lost its signed coefficients");
  }
  list.end();
  return Fail("record both diffuse SH coefficient planes");
}

#include "nrd_sigma_fixture.inl"
#include "nrd_occlusion_fixture.inl"

using DispatchFixture = bool (*)(RenderDevice&, RenderShaderFormat);

bool RunVulkan(const char* adapter, bool filter, const char* replay = nullptr, bool history_fixture = false,
               bool spherical_harmonics = false, DispatchFixture fixture = nullptr) {
  VulkanValidation validation;
  validation.need_timeline = filter || history_fixture;
  auto render_interface = validation.Open();
  if (!render_interface) return Fail("open Vulkan with validation");
  constexpr auto format = RenderShaderFormat::SPIRV;
  std::vector<Pixel> resized;
  bool passed = true;
  for (int cycle = 0; cycle < (filter ? 2 : 1) && passed; ++cycle) {
    auto device = render_interface->createDevice(adapter);
    if (device) std::cout << "adapter=" << device->getDescription().name << " device-cycle=" << cycle << '\n';
    const bool format_ok = device && CheckVulkanFormat(*device, validation.device_features) &&
                           ((!filter && !replay && !spherical_harmonics) || CheckFilterFormats(*device, format));
    if (!format_ok) passed = Fail("Vulkan device or format support");
    else if (fixture) passed = fixture(*device, format);
    else if (history_fixture) passed = RunHistory(*device, format, replay);
    else if (replay) passed = RunReplay(*device, format, replay);
    else if (spherical_harmonics) passed = RunDiffuseSh(*device, format);
    else if (!filter) passed = RunReference(*device, format);
    else if (cycle == 0) passed = RunFilter(*device, format, resized);
    else passed = CheckRecreatedFilter(*device, format, resized);
    std::cout << "Vulkan device teardown begin cycle=" << cycle << '\n';
    device.reset();
    std::cout << "Vulkan device teardown end cycle=" << cycle << '\n';
  }
  validation.Close(*render_interface);
  render_interface.reset();
  std::cout << "Vulkan validation warnings/errors=" << validation.messages.load() << '\n';
  return passed && validation.messages == 0;
}

#if defined(_WIN32)
bool software_device = false;

// Plume picks a hardware adapter; this puts the Windows software adapter (WARP) in its place, so a fixture that drives the
// descriptor heaps to their limits never reaches a vendor driver.
void UseSoftwareDevice(void*, ID3D12Device8** device) {
  IDXGIFactory4* factory = nullptr;
  IDXGIAdapter* adapter = nullptr;
  ID3D12Device8* warp = nullptr;
  if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))) &&
      SUCCEEDED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&warp)))) {
    (*device)->Release();
    *device = warp;
    software_device = true;
    std::cout << "software adapter (WARP) in place of the hardware adapter\n";
  } else {
    std::cerr << "the software adapter could not be created\n";
  }
  if (adapter) adapter->Release();
  if (factory) factory->Release();
}

uint32_t Used(const D3D12DescriptorHeapAllocator& heap) { return heap.heapSize - heap.freeSize; }

// The game keeps several SIGMA instances for the lights near the camera, and each restarting one records 16 dispatches a
// frame with two frames in flight. The dispatches' samplers are part of their pipelines, so the 512 sampler descriptors
// Plume leaves free are not spent however many instances record (they used to be: two per dispatch, and the heap ran out
// at eight instances). The second leg fills the view heap: a frame that cannot get its descriptors is turned down with a
// reason, releases what it took, and records again once there is room.
bool RunSamplerHeap(RenderDevice& device, RenderShaderFormat format) {
  constexpr uint16_t width = 64, height = 48;
  constexpr uint32_t instance_count = 12, frames_in_flight = 2;
  if (!software_device) return Fail("this fixture runs on the software adapter only");
  auto& native = static_cast<D3D12Device&>(device);
  const auto views = [&] { return Used(*native.viewHeapAllocator); };
  const auto samplers = [&] { return Used(*native.samplerHeapAllocator); };
  // The game's bindless table holds half of the sampler heap, so the dispatches have 512 descriptors, not 1024.
  constexpr uint32_t bindless_samplers = 512;
  const uint32_t bindless = native.samplerHeapAllocator->allocate(bindless_samplers);
  if (bindless == D3D12DescriptorHeapAllocator::INVALID_OFFSET) return Fail("take the bindless share of the sampler heap");
  const uint32_t samplers_start = samplers();
  std::cout << "free sampler descriptors " << native.samplerHeapAllocator->freeSize << " of " << native.samplerHeapAllocator->heapSize
            << ", free view descriptors " << native.viewHeapAllocator->freeSize << " of " << native.viewHeapAllocator->heapSize << '\n';

  Image motion, normal, view_z;
  if (!motion.Init(device, kStorage, width, height, kFormat) ||
      !normal.Init(device, RenderTextureFlag::NONE, width, height, RenderFormat::R10G10B10A2_UNORM) ||
      !view_z.Init(device, RenderTextureFlag::NONE, width, height, RenderFormat::R32_FLOAT)) return Fail("create SIGMA guides");
  struct Light {
    std::unique_ptr<NrdDispatch> dispatch;
    Image penumbra, output;
  };
  std::vector<Light> lights(instance_count);
  for (auto& light : lights) {
    light.dispatch = NrdDispatch::CreateSigma(device, format, kNrd, {}, width, height);
    if (!light.dispatch || !light.penumbra.Init(device, kStorage, width, height, RenderFormat::R16_FLOAT) ||
        !light.output.Init(device, kStorage, width, height, RenderFormat::R8_UNORM)) return Fail("create SIGMA instances");
  }
  auto queue = device.createCommandQueue(RenderCommandListType::DIRECT);
  if (!queue) return Fail("create queue");
  const uint32_t views_ready = views();
  nrd::SigmaSettings settings;
  settings.lightDirection[0] = 0.6f;
  settings.lightDirection[2] = 0.8f;
  const auto record = [&](Light& light, RenderCommandList& list, uint32_t index) {
    auto common = CommonSettings(width, height);
    common.frameIndex = index;
    common.accumulationMode = nrd::AccumulationMode::CLEAR_AND_RESTART;
    const NrdSigmaPlanes planes{motion.Plane(), normal.Plane(), view_z.Plane(), light.penumbra.Plane(), light.output.Plane()};
    return light.dispatch->RecordSigma(list, common, settings, planes);
  };

  struct InFlight {
    std::unique_ptr<RenderCommandList> list;
    std::unique_ptr<RenderCommandFence> fence;
    std::vector<std::unique_ptr<NrdDispatch::Frame>> frames;
    bool sent = false;
  };
  std::array<InFlight, frames_in_flight> flight;
  // Nothing recorded is dropped while the queue may still run it.
  const auto drain = [&] {
    for (auto& slot : flight) {
      if (slot.sent) queue->waitForCommandFence(slot.fence.get());
    }
  };
  uint32_t views_per_frame = 0;
  std::array<uint32_t, frames_in_flight> sampler_growth{};
  for (uint32_t i = 0; i < frames_in_flight; ++i) {
    auto& slot = flight[i];
    slot.list = queue->createCommandList();
    slot.fence = device.createCommandFence();
    if (!slot.list || !slot.fence) return Fail("create frame list");
    slot.list->begin();
    const uint32_t before = views();
    uint32_t dispatches = 0;
    for (auto& light : lights) {
      auto frame = record(light, *slot.list, i);
      if (!frame) {
        slot.list->end();
        std::cerr << "FAIL SIGMA instance " << slot.frames.size() << " of frame " << i << " was turned down: "
                  << (light.dispatch->last_failure() ? light.dispatch->last_failure() : "no reason") << '\n';
        drain();
        return false;
      }
      dispatches = frame->dispatch_count();
      slot.frames.push_back(std::move(frame));
    }
    slot.list->end();
    queue->executeCommandLists(slot.list.get(), slot.fence.get());
    slot.sent = true;
    for (auto& frame : slot.frames) frame->MarkSubmitted();
    views_per_frame = views() - before;
    sampler_growth[i] = samplers() - samplers_start;
    std::cout << "frame " << i << ": " << instance_count << " restarting SIGMA instances of " << dispatches << " dispatches, view descriptors +"
              << views_per_frame << ", sampler descriptors +" << sampler_growth[i] << '\n';
  }
  drain();
  if (views_per_frame == 0) return Fail("a SIGMA frame took no descriptors: the fixture records nothing");
  if (samplers() != samplers_start) return Fail("SIGMA frames take descriptors from the sampler heap");
  for (auto& slot : flight) slot.frames.clear();
  if (views() != views_ready || samplers() != samplers_start) return Fail("released frames did not return their descriptors");

  // Leg two: the view heap is full, but for half of one instance's frame.
  const uint32_t per_instance = views_per_frame / instance_count;
  const uint32_t keep = std::max(1u, per_instance / 2);
  std::vector<std::pair<uint32_t, uint32_t>> taken;
  for (uint32_t chunk = native.viewHeapAllocator->freeSize; native.viewHeapAllocator->freeSize > keep && chunk > 0;) {
    chunk = std::min(chunk, native.viewHeapAllocator->freeSize - keep);
    const uint32_t offset = native.viewHeapAllocator->allocate(chunk);
    if (offset == D3D12DescriptorHeapAllocator::INVALID_OFFSET) chunk /= 2;
    else taken.emplace_back(offset, chunk);
  }
  const uint32_t views_full = views();
  std::cout << "view heap filled to " << native.viewHeapAllocator->freeSize << " free descriptors; one instance's frame takes " << per_instance << '\n';
  auto list = queue->createCommandList();
  auto fence = device.createCommandFence();
  if (!list || !fence) return Fail("create failure leg list");
  list->begin();
  auto refused = record(lights[0], *list, 0);
  const char* reason = lights[0].dispatch->last_failure();
  std::cout << "full view heap: " << (refused ? "RECORDED" : "turned down") << ", reason \"" << (reason ? reason : "none") << "\"\n";
  const bool kept_nothing = views() == views_full && samplers() == samplers_start;
  for (const auto& [offset, size] : taken) native.viewHeapAllocator->free(offset, size);
  if (refused) {
    list->end();
    return Fail("a SIGMA frame without descriptors was recorded");
  }
  if (!reason || std::string_view(reason).find("descriptor") == std::string_view::npos) {
    list->end();
    return Fail("the turned down frame names no descriptor reason");
  }
  if (!kept_nothing) {
    list->end();
    return Fail("a turned down frame kept descriptors");
  }
  auto again = record(lights[0], *list, 1);
  list->end();
  if (!again) return Fail("a SIGMA frame did not record once the view heap had room");
  queue->executeCommandLists(list.get(), fence.get());
  again->MarkSubmitted();
  queue->waitForCommandFence(fence.get());
  again.reset();
  if (views() != views_ready || samplers() != samplers_start) return Fail("failure leg left descriptors taken");

  // Leg three: the debug injection refuses the set of the fourth dispatch while the heap has room. The frame is turned down with
  // the reason of a full heap, the sets the first three dispatches took are given back, and the next frame records.
  {
    auto injected_list = queue->createCommandList();
    auto injected_fence = device.createCommandFence();
    if (!injected_list || !injected_fence) return Fail("create injection leg list");
    injected_list->begin();
    const uint32_t views_before = views();
    lights[0].dispatch->InjectSetFailure(true);
    auto injected = record(lights[0], *injected_list, 2);
    const char* injected_reason = lights[0].dispatch->last_failure();
    const bool injected_kept_nothing = views() == views_before && samplers() == samplers_start;
    lights[0].dispatch->InjectSetFailure(false);
    std::cout << "injected set failure: " << (injected ? "RECORDED" : "turned down") << ", reason \"" << (injected_reason ? injected_reason : "none") << "\"\n";
    if (injected) {
      injected_list->end();
      return Fail("a SIGMA frame recorded while its descriptor set failure was injected");
    }
    if (!injected_reason || std::string_view(injected_reason).find("descriptor") == std::string_view::npos) {
      injected_list->end();
      return Fail("the injected failure names no descriptor reason");
    }
    if (!injected_kept_nothing) {
      injected_list->end();
      return Fail("an injected failure kept descriptors");
    }
    auto recovered = record(lights[0], *injected_list, 3);
    injected_list->end();
    if (!recovered) return Fail("a SIGMA frame did not record once the injection was off");
    queue->executeCommandLists(injected_list.get(), injected_fence.get());
    recovered->MarkSubmitted();
    queue->waitForCommandFence(injected_fence.get());
    recovered.reset();
    if (views() != views_ready || samplers() != samplers_start) return Fail("injection leg left descriptors taken");
  }
  native.samplerHeapAllocator->free(bindless, bindless_samplers);
  std::cout << "SIGMA descriptors: the sampler heap stayed at " << samplers_start << " used; a full view heap and an injected failure each turned a frame down and recovered\n";
  return true;
}

bool RunD3D12(const char* adapter, bool filter, bool gpu_based, const char* replay = nullptr, bool history_fixture = false,
              bool spherical_harmonics = false, DispatchFixture fixture = nullptr, bool software = false) {
  if (!EnableD3D12Validation(gpu_based)) return false;
  D3D12InterfaceHooks hooks;
  if (software) hooks.upgradeDevice = UseSoftwareDevice;
  auto render_interface = CreateD3D12Interface(hooks);
  constexpr auto format = RenderShaderFormat::DXIL;
  std::vector<Pixel> resized;
  bool passed = true;
  for (int cycle = 0; cycle < (filter ? 2 : 1) && passed; ++cycle) {
    auto device = render_interface ? render_interface->createDevice(adapter) : nullptr;
    if (!device) return Fail("open D3D12 device");
    auto* native = static_cast<D3D12Device&>(*device).d3d;
    ID3D12InfoQueue* info = nullptr;
    if (FAILED(native->QueryInterface(IID_PPV_ARGS(&info)))) return Fail("D3D12 debug message queue unavailable");
    std::cout << "D3D12 debug layer active; adapter=" << device->getDescription().name << " device-cycle=" << cycle << '\n';
    if (!CheckD3D12Format(*device) || ((filter || replay || spherical_harmonics) && !CheckFilterFormats(*device, format))) {
      passed = Fail("D3D12 format support");
    } else if (fixture) passed = fixture(*device, format);
    else if (history_fixture) passed = RunHistory(*device, format, replay);
    else if (replay) passed = RunReplay(*device, format, replay);
    else if (spherical_harmonics) passed = RunDiffuseSh(*device, format);
    else if (!filter) passed = RunReference(*device, format);
    else if (cycle == 0) passed = RunFilter(*device, format, resized);
    else passed = CheckRecreatedFilter(*device, format, resized);
    std::cout << "D3D12 Plume device teardown begin cycle=" << cycle << '\n';
    device.reset();
    std::cout << "D3D12 Plume device teardown end cycle=" << cycle << '\n';
    std::cout << "D3D12 validation count covers Plume teardown up to the final debug-device release\n";
    passed = CheckD3D12Messages(*info) && passed;
    std::cout << "D3D12 debug device release begin cycle=" << cycle << '\n';
    info->Release();
    std::cout << "D3D12 debug device release end cycle=" << cycle << '\n';
  }
  return passed;
}
#endif

}  // namespace

int main(int argc, char** argv) {
  std::cout << std::unitbuf;
  if (argc >= 3 && argc <= 5) {
    const std::string_view backend = argv[1];
    const std::string_view fixture = argv[2];
    const bool filter = fixture == "filter";
    const char* adapter = argc >= 4 ? argv[3] : "";
    const bool gpu_based = argc == 5 && std::string_view(argv[4]) == "--gpu-validation";
    if ((fixture == "sigma" || fixture == "occlusion") && argc < 5) {
      const auto run_fixture = fixture == "sigma" ? RunSigma : RunOcclusion;
#if defined(LARECOMP_NRD_TEST_HAS_VULKAN)
      if (backend == "vulkan") return RunVulkan(adapter, false, nullptr, false, false, run_fixture) ? 0 : 1;
#endif
#if defined(LARECOMP_NRD_TEST_HAS_D3D12)
      if (backend == "d3d12") return RunD3D12(adapter, false, false, nullptr, false, false, run_fixture) ? 0 : 1;
#endif
    }
    if ((fixture == "replay" || fixture == "history") && argc >= 4) {
      const bool history_fixture = fixture == "history";
      const char* replay_adapter = argc == 5 ? argv[4] : "";
#if defined(LARECOMP_NRD_TEST_HAS_VULKAN)
      if (backend == "vulkan") return RunVulkan(replay_adapter, false, argv[3], history_fixture) ? 0 : 1;
#endif
#if defined(LARECOMP_NRD_TEST_HAS_D3D12)
      if (backend == "d3d12") return RunD3D12(replay_adapter, false, false, argv[3], history_fixture) ? 0 : 1;
#endif
    }
#if defined(LARECOMP_NRD_TEST_HAS_D3D12)
    if (backend == "d3d12" && fixture == "sampler-heap" && argc < 5) {
      return RunD3D12(adapter, false, false, nullptr, false, false, RunSamplerHeap, true) ? 0 : 1;
    }
#endif
    if (filter || fixture == "reference" || fixture == "diffuse-sh") {
      const bool spherical_harmonics = fixture == "diffuse-sh";
#if defined(LARECOMP_NRD_TEST_HAS_VULKAN)
      if (backend == "vulkan" && argc < 5) return RunVulkan(adapter, filter, nullptr, false, spherical_harmonics) ? 0 : 1;
#endif
#if defined(LARECOMP_NRD_TEST_HAS_D3D12)
      if (backend == "d3d12" && (argc < 5 || (filter && gpu_based))) {
        return RunD3D12(adapter, filter, gpu_based, nullptr, false, spherical_harmonics) ? 0 : 1;
      }
#endif
    }
  }
  std::cerr << "Usage: larecomp_nrd_dispatch_test {d3d12|vulkan} {reference|filter|diffuse-sh|sigma|occlusion} [adapter]\n"
               "       larecomp_nrd_dispatch_test d3d12 sampler-heap [adapter]   (software adapter; a hardware adapter is only asked for its name)\n"
               "       larecomp_nrd_dispatch_test {d3d12|vulkan} {replay|history} <bounce guide stream> [adapter]\n"
               "Use d3d12 filter <adapter> --gpu-validation for the GPU validation run.\n";
  return 2;
}
