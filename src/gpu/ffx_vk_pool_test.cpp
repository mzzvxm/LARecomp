// Check of ffx_vk_pool.h: the descriptor pool the FidelityFX Vulkan backend asks for is made smaller on
// the way to the driver, and nothing else is changed. A program of its own: it needs Vulkan's headers,
// no loader, no SDK and no GPU, and exits 0 when every check holds.
//
//   cmake --build <build dir> --target larecomp_ffx_vk_pool_test     (src/gpu/CMakeLists.txt)
//   <build dir>/src/gpu/larecomp_ffx_vk_pool_test

#include <cstdio>
#include <string>
#include <vector>

#include "ffx_vk_pool.h"

using namespace mcla::gpu::ffx_vk_pool;

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAILED: %s\n", what.c_str());
  }
}

// What the made-up driver was last asked for.
std::vector<VkDescriptorPoolSize> g_sizes;
uint32_t g_max_sets = 0;
VkDescriptorPoolCreateFlags g_flags = 0;
VkResult g_result = VK_SUCCESS;

VKAPI_ATTR VkResult VKAPI_CALL DriverCreatePool(VkDevice, const VkDescriptorPoolCreateInfo* info,
                                                const VkAllocationCallbacks*, VkDescriptorPool*) {
  g_sizes.assign(info->pPoolSizes, info->pPoolSizes + info->poolSizeCount);
  g_max_sets = info->maxSets;
  g_flags = info->flags;
  return g_result;
}
VKAPI_ATTR void VKAPI_CALL DriverOther() {}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL DriverGet(VkDevice, const char* name) {
  const std::string asked = name;
  if (asked == "vkCreateDescriptorPool") return reinterpret_cast<PFN_vkVoidFunction>(&DriverCreatePool);
  if (asked == "vkCreateImage") return &DriverOther;
  return nullptr;
}

// The backend's pool as ffx_vk.cpp writes it, for `contexts` effect contexts.
std::vector<VkDescriptorPoolSize> Asked(uint32_t contexts) {
  const uint32_t count = contexts * 512 * 200 * 4 * 10;
  return {{VK_DESCRIPTOR_TYPE_SAMPLER, count},        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, count},
          {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, count},  {VK_DESCRIPTOR_TYPE_SAMPLER, count},
          {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, count}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, count}};
}

VkResult Make(PFN_vkCreateDescriptorPool create, const std::vector<VkDescriptorPoolSize>& sizes,
              uint32_t max_sets) {
  VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
  info.maxSets = max_sets;
  info.poolSizeCount = uint32_t(sizes.size());
  info.pPoolSizes = sizes.data();
  VkDescriptorPool pool = VK_NULL_HANDLE;
  return create(VK_NULL_HANDLE, &info, nullptr, &pool);
}

bool Same(const std::vector<VkDescriptorPoolSize>& a, const std::vector<VkDescriptorPoolSize>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (a[i].type != b[i].type || a[i].descriptorCount != b[i].descriptorCount) return false;
  }
  return true;
}

}  // namespace

int main() {
  const PFN_vkGetDeviceProcAddr get = Wrap(&DriverGet);
  Check(get(VK_NULL_HANDLE, "vkCreateImage") == &DriverOther, "another function is the driver's own");
  Check(get(VK_NULL_HANDLE, "vkNoSuchThing") == nullptr, "a function the driver has not stays absent");
  const auto create =
      reinterpret_cast<PFN_vkCreateDescriptorPool>(get(VK_NULL_HANDLE, "vkCreateDescriptorPool"));
  Check(create != nullptr && create != &DriverCreatePool, "the pool's creation goes through ours");

  // The upscaler's backend has one context, frame generation's have one and two.
  for (uint32_t contexts : {1u, 2u}) {
    const std::string name = std::to_string(contexts) + " context(s): ";
    const uint32_t sets = contexts * 8000;
    g_result = VK_SUCCESS;
    Check(Make(create, Asked(contexts), sets) == VK_SUCCESS, name + "made");
    Check(g_max_sets == sets, name + "as many sets as asked");
    Check(g_flags == VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT, name + "flags kept");
    const std::vector<VkDescriptorPoolSize> expected = {
        {VK_DESCRIPTOR_TYPE_SAMPLER, sets * 64},        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, sets * 64},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, sets * 64},  {VK_DESCRIPTOR_TYPE_SAMPLER, sets * 64},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, sets * 64}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, sets * 128}};
    Check(Same(g_sizes, expected), name + "64 descriptors a set, 128 storage buffers");
  }

  g_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
  Check(Make(create, Asked(1), 8000) == VK_ERROR_OUT_OF_DEVICE_MEMORY, "the driver's refusal is passed back");
  g_result = VK_SUCCESS;

  // Pools of another shape are the driver's business.
  const auto untouched = [&](const std::vector<VkDescriptorPoolSize>& sizes, uint32_t sets,
                             const char* what) {
    Make(create, sizes, sets);
    Check(g_max_sets == sets && Same(g_sizes, sizes), what);
  };
  untouched({{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 4096}}, 4, "a small pool of its own");
  std::vector<VkDescriptorPoolSize> half = Asked(1);
  for (VkDescriptorPoolSize& row : half) row.descriptorCount /= 2;
  untouched(half, 4000, "512 a set, in a number of sets the backend's never has");
  std::vector<VkDescriptorPoolSize> other = Asked(1);
  other[2].descriptorCount /= 2;
  untouched(other, 8000, "one row that is not 512 a set (a newer runtime may size it otherwise)");
  other = Asked(1);
  other[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  untouched(other, 8000, "a type the backend's pool does not have");

  // A pool with an extension chained to it is not one the backend makes.
  const std::vector<VkDescriptorPoolSize> chained = Asked(1);
  VkDescriptorPoolInlineUniformBlockCreateInfo inline_blocks{
      VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_INLINE_UNIFORM_BLOCK_CREATE_INFO};
  VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, &inline_blocks};
  info.maxSets = 8000;
  info.poolSizeCount = uint32_t(chained.size());
  info.pPoolSizes = chained.data();
  VkDescriptorPool pool = VK_NULL_HANDLE;
  create(VK_NULL_HANDLE, &info, nullptr, &pool);
  Check(Same(g_sizes, chained), "a pool with an extension chained");

  // The sizes the Linux module asks for (built from source with the smaller pool) stay as they are.
  untouched({{VK_DESCRIPTOR_TYPE_SAMPLER, 8000 * 64}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8000 * 128}}, 8000,
            "a pool that is already small");

  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
