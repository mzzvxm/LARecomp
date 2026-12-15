// A descriptor set that the device cannot hold is refused, not half built.
//
// D3D12 runs on the software adapter (WARP), so a broken build that writes a descriptor through an invalid heap
// offset faults in WARP and not in a graphics driver. Vulkan makes its sets from pools, and a pool that cannot be
// made is a fault the test injects at the loader. A machine without the adapter or the loader says SKIPPED.
// Runs with no arguments; exit 0 passes or skips.
#include <plume_render_interface.h>
#include <plume_render_interface_builders.h>
#if defined(LARECOMP_PLUME_DESCRIPTOR_TEST_HAS_D3D12)
#include <plume_d3d12.h>
#endif
#if defined(LARECOMP_PLUME_DESCRIPTOR_TEST_HAS_VULKAN)
#include <plume_vulkan.h>
#endif

#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

namespace {

using namespace plume;
int g_failures = 0;
int g_skipped = 0;

#define CHECK(condition)                                                              \
  do {                                                                                \
    if (!(condition)) {                                                               \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);       \
      ++g_failures;                                                                   \
    }                                                                                 \
  } while (false)

// One range of `count` descriptors of the kind `type`, as a set a device can make.
RenderDescriptorSetBuilder SetOf(RenderDescriptorRangeType type, uint32_t count) {
  RenderDescriptorSetBuilder builder;
  builder.begin();
  builder.addRange({type, 0, count, nullptr});
  builder.end();
  return builder;
}

#if defined(LARECOMP_PLUME_DESCRIPTOR_TEST_HAS_D3D12)

void UseSoftwareAdapter(void*, ID3D12Device8** device) {
  IDXGIFactory4* factory = nullptr;
  IDXGIAdapter* adapter = nullptr;
  ID3D12Device8* software = nullptr;
  if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))) &&
      SUCCEEDED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&software)))) {
    (*device)->Release();
    *device = software;
  } else if (software) {
    software->Release();
  }
  if (adapter) adapter->Release();
  if (factory) factory->Release();
}

uint32_t Used(const D3D12DescriptorHeapAllocator& heap) { return heap.heapSize - heap.freeSize; }

// The bytes of the first slots of a heap. On the software adapter a descriptor handle is the address of its slot, so a
// write that a set should not have made shows as a change here.
std::vector<uint8_t> Slots(const D3D12DescriptorHeapAllocator& heap, uint32_t count = 8) {
  std::vector<uint8_t> bytes;
  for (uint32_t slot = 0; slot < count; ++slot) {
    const auto* at = reinterpret_cast<const uint8_t*>(heap.getCPUHandleAt(slot).ptr);
    bytes.insert(bytes.end(), at, at + heap.descriptorHandleIncrement);
  }
  return bytes;
}

void TestD3D12() {
  D3D12InterfaceHooks hooks;
  hooks.upgradeDevice = UseSoftwareAdapter;
  auto render_interface = CreateD3D12Interface(hooks);
  auto device = render_interface ? render_interface->createDevice("") : nullptr;
  if (!device) {
    std::puts("SKIPPED D3D12: no device");
    ++g_skipped;
    return;
  }
  auto& native = static_cast<D3D12Device&>(*device);
  auto& views = *native.viewHeapAllocator;
  auto& samplers = *native.samplerHeapAllocator;
  const uint32_t view_start = Used(views), sampler_start = Used(samplers);
  const uint32_t view_free = views.freeSize, sampler_free = samplers.freeSize;
  std::printf("D3D12 heaps: %u view and %u sampler descriptors free\n", view_free, sampler_free);

  // An immutable sampler is a static sampler of the root signature: it takes no sampler heap slot.
  {
    auto sampler = device->createSampler({});
    RenderDescriptorSetBuilder builder;
    builder.begin();
    builder.addConstantBuffer(0);
    builder.addImmutableSampler(1, sampler.get());
    builder.addImmutableSampler(2, sampler.get());
    builder.end();
    auto set = builder.create(device.get());
    CHECK(sampler && set);
    CHECK(Used(samplers) == sampler_start);
    RenderPipelineLayoutBuilder layout;
    layout.begin(false, false);
    layout.addDescriptorSet(builder);
    layout.end();
    CHECK(layout.create(device.get()));
  }
  CHECK(Used(views) == view_start && Used(samplers) == sampler_start);

  // The view heap is full.
  {
    auto all = SetOf(RenderDescriptorRangeType::TEXTURE, view_free).create(device.get());
    CHECK(all && views.freeSize == 0);
    const auto one = SetOf(RenderDescriptorRangeType::TEXTURE, 1);
    CHECK(!one.create(device.get()));
    CHECK(views.freeSize == 0 && Used(samplers) == sampler_start);
    all.reset();
    CHECK(Used(views) == view_start);
    CHECK(one.create(device.get()));
    CHECK(Used(views) == view_start);
  }

  // The sampler heap is full after the set's views were made.
  {
    auto all = SetOf(RenderDescriptorRangeType::SAMPLER, sampler_free).create(device.get());
    CHECK(all && samplers.freeSize == 0);
    RenderDescriptorSetBuilder mixed;
    mixed.begin();
    mixed.addTexture(0, 3);
    mixed.addSampler(1);
    mixed.end();
    CHECK(!mixed.create(device.get()));
    CHECK(Used(views) == view_start && samplers.freeSize == 0);
    all.reset();
    CHECK(Used(samplers) == sampler_start);
    auto fits = mixed.create(device.get());
    CHECK(fits && Used(views) == view_start + 3 && Used(samplers) == sampler_start + 1);
  }
  CHECK(Used(views) == view_start && Used(samplers) == sampler_start);

  // A set made without room, built directly, ignores every write instead of sending it past the heap, and
  // gives back nothing it never had. The first has no views to give, the second lost its samplers.
  if (g_failures == 0) {
    auto sampler = device->createSampler({});
    auto buffer = device->createBuffer(RenderBufferDesc::UploadBuffer(256, RenderBufferFlag::CONSTANT));
    auto texture = device->createTexture(RenderTextureDesc::Texture2D(4, 4, 1, RenderFormat::R8G8B8A8_UNORM, RenderTextureFlag::NONE));
    auto texture_view = texture ? texture->createTextureView(RenderTextureViewDesc::Texture2D(RenderFormat::R8G8B8A8_UNORM)) : nullptr;
    CHECK(sampler && buffer && texture && texture_view);
    RenderDescriptorSetBuilder mixed;
    mixed.begin();
    mixed.addConstantBuffer(0);
    mixed.addTexture(1);
    mixed.addSampler(2);
    mixed.end();
    for (const auto type : {RenderDescriptorRangeType::TEXTURE, RenderDescriptorRangeType::SAMPLER}) {
      const bool views_full = type == RenderDescriptorRangeType::TEXTURE;
      auto hold = SetOf(type, views_full ? view_free : sampler_free).create(device.get());
      CHECK(hold);
      const auto view_slots = Slots(views), sampler_slots = Slots(samplers);
      {
        D3D12DescriptorSet orphan(&native, mixed.descriptorSetDesc);
        CHECK(orphan.viewAllocation.count == 0 && orphan.samplerAllocation.count == 0);
        CHECK(Used(views) == view_start + (views_full ? view_free : 0));
        orphan.setSampler(2, sampler.get());
        orphan.setBuffer(0, buffer.get(), 256, nullptr, nullptr);
        orphan.setTexture(1, texture.get(), RenderTextureLayout::SHADER_READ, texture_view.get());
      }
      CHECK(Slots(views) == view_slots);      // nothing written into the first view slots, that another set may own
      CHECK(Slots(samplers) == sampler_slots);
      CHECK(Used(views) == view_start + (views_full ? view_free : 0));
      CHECK(Used(samplers) == sampler_start + (views_full ? 0 : sampler_free));
      std::printf("D3D12 writes into a set without room (%s full) were ignored\n", views_full ? "view heap" : "sampler heap");
    }
  }
  CHECK(Used(views) == view_start && Used(samplers) == sampler_start);
  device.reset();
}

#endif

#if defined(LARECOMP_PLUME_DESCRIPTOR_TEST_HAS_VULKAN)

struct VulkanFaults {
  PFN_vkGetInstanceProcAddr loader = nullptr;
  PFN_vkCreateDescriptorPool create_pool = nullptr;
  PFN_vkAllocateDescriptorSets allocate = nullptr;
  bool fail_pool = false;
  bool fail_allocate = false;
  uint32_t pools_refused = 0;
  uint32_t allocations_refused = 0;
  static VulkanFaults* current;

  static VKAPI_ATTR VkResult VKAPI_CALL CreatePool(VkDevice device, const VkDescriptorPoolCreateInfo* info,
                                                   const VkAllocationCallbacks* allocator, VkDescriptorPool* pool) {
    if (current->fail_pool) {
      ++current->pools_refused;
      *pool = VK_NULL_HANDLE;
      return VK_ERROR_OUT_OF_POOL_MEMORY;
    }
    return current->create_pool(device, info, allocator, pool);
  }

  static VKAPI_ATTR VkResult VKAPI_CALL Allocate(VkDevice device, const VkDescriptorSetAllocateInfo* info,
                                                 VkDescriptorSet* sets) {
    if (current->fail_allocate) {
      ++current->allocations_refused;
      sets[0] = VK_NULL_HANDLE;
      return VK_ERROR_OUT_OF_POOL_MEMORY;
    }
    return current->allocate(device, info, sets);
  }

  static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetProc(VkInstance instance, const char* name) {
    if (instance && std::strcmp(name, "vkCreateDescriptorPool") == 0) {
      current->create_pool = reinterpret_cast<PFN_vkCreateDescriptorPool>(current->loader(instance, name));
      return reinterpret_cast<PFN_vkVoidFunction>(CreatePool);
    }
    if (instance && std::strcmp(name, "vkAllocateDescriptorSets") == 0) {
      current->allocate = reinterpret_cast<PFN_vkAllocateDescriptorSets>(current->loader(instance, name));
      return reinterpret_cast<PFN_vkVoidFunction>(Allocate);
    }
    return current->loader(instance, name);
  }
};

VulkanFaults* VulkanFaults::current = nullptr;

void TestVulkan() {
  if (volkInitialize() != VK_SUCCESS) {
    std::puts("SKIPPED Vulkan: no loader");
    ++g_skipped;
    return;
  }
  VulkanFaults faults;
  faults.loader = vkGetInstanceProcAddr;
  VulkanFaults::current = &faults;
  VulkanInterfaceHooks hooks;
  hooks.getInstanceProcAddr = VulkanFaults::GetProc;
  auto render_interface = CreateVulkanInterface(hooks);
  auto device = render_interface ? render_interface->createDevice("") : nullptr;
  if (!device) {
    std::puts("SKIPPED Vulkan: no device");
    ++g_skipped;
    return;
  }
  const auto one = SetOf(RenderDescriptorRangeType::TEXTURE, 1);
  auto fits = one.create(device.get());
  CHECK(fits);
  CHECK(faults.pools_refused == 0 && faults.allocations_refused == 0);

  // The pool cannot be made.
  faults.fail_pool = true;
  CHECK(!one.create(device.get()));
  CHECK(faults.pools_refused == 1);
  faults.fail_pool = false;

  // The pool exists and the set cannot be taken from it.
  faults.fail_allocate = true;
  CHECK(!one.create(device.get()));
  CHECK(faults.allocations_refused == 1);
  faults.fail_allocate = false;

  // A device that recovered makes sets again, and the set that exists is unharmed.
  auto again = one.create(device.get());
  CHECK(again);
  auto sampler = device->createSampler({});
  RenderDescriptorSetBuilder immutable;
  immutable.begin();
  immutable.addConstantBuffer(0);
  immutable.addImmutableSampler(1, sampler.get());
  immutable.end();
  CHECK(sampler && immutable.create(device.get()));
  fits.reset();
  again.reset();
  sampler.reset();
  device.reset();
  render_interface.reset();
  VulkanFaults::current = nullptr;
}

#endif

}  // namespace

int main() {
#if defined(LARECOMP_PLUME_DESCRIPTOR_TEST_HAS_D3D12)
  TestD3D12();
#endif
#if defined(LARECOMP_PLUME_DESCRIPTOR_TEST_HAS_VULKAN)
  TestVulkan();
#endif
  if (g_failures) {
    std::fprintf(stderr, "plume descriptor set test: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("plume descriptor set test: %s\n", g_skipped ? "PASS (some backends SKIPPED)" : "PASS");
  return 0;
}
