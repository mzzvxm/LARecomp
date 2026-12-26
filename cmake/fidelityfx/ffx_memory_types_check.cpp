// Runs the memory type search of the patched backend over made-up devices. ffx_find_memory_type.inc
// is that function, cut out of the generated ffx_vk.cpp at configure time.
#include <cstdio>
#include <initializer_list>
#include <utility>

#include "ffx_memory_types.h"

namespace {
VkPhysicalDeviceMemoryProperties device{};
void Query(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* out) { *out = device; }
}  // namespace

#define FFX_ASSERT(condition) ((void)0)
#define FFX_VK(name) Query
#include "ffx_find_memory_type.inc"

namespace {
constexpr VkMemoryPropertyFlags DL = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
constexpr VkMemoryPropertyFlags HV = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
constexpr VkMemoryPropertyFlags HC = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
constexpr VkMemoryPropertyFlags CA = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
constexpr VkMemoryPropertyFlags UC =
    VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD | VK_MEMORY_PROPERTY_DEVICE_UNCACHED_BIT_AMD;

int failures = 0;

// `upload` is the request the backend makes for its constant buffers.
void Check(const char* name, std::initializer_list<VkMemoryPropertyFlags> types, uint32_t allowed,
           uint32_t image, uint32_t upload) {
    device = {};
    for (VkMemoryPropertyFlags flags : types) {
        device.memoryTypes[device.memoryTypeCount++].propertyFlags = flags;
    }
    const VkPhysicalDevice handle = reinterpret_cast<VkPhysicalDevice>(&device);
    const VkMemoryRequirements needs{1, 1, allowed};
    for (const auto& [requested, expected] : {std::pair{DL, image}, std::pair{DL | HV, upload}}) {
        VkMemoryPropertyFlags got = 0;
        const uint32_t type = findMemoryTypeIndex(handle, needs, requested, got);
        if (type != expected || (type != UINT32_MAX && got != device.memoryTypes[type].propertyFlags)) {
            std::printf("FidelityFX memory types, %s, request %#x: type %u, expected %u\n", name,
                        unsigned(requested), type, expected);
            ++failures;
        }
    }
}
}  // namespace

int main() {
    // RADV keeps its 32-bit types (1, 4 and 6 below) out of what an image or buffer may use.
    constexpr uint32_t kRadv = 0b11110101101;
    // Integrated Radeon (Phoenix, Van Gogh): a carveout heap and system memory.
    Check("RADV integrated",
          {DL, DL, HV | HC, DL | HV | HC, DL | HV | HC, HV | HC | CA, HV | HC | CA, DL | UC,
           HV | HC | UC, DL | HV | HC | UC, HV | HC | CA | UC},
          kRadv, 0, 2);
    // The same with one heap (radv_enable_unified_heap_on_apu): no system memory types.
    Check("RADV integrated, one heap",
          {DL, DL, DL | HV | HC, DL | HV | HC, DL | UC, DL | HV | HC | UC}, 0b110101, 0, 2);
    // A dedicated Radeon up to GFX11.5 has the same flags in the same order as an integrated one.
    Check("RADV dedicated",
          {DL, DL, HV | HC, DL | HV | HC, DL | HV | HC, HV | HC | CA, HV | HC | CA, DL | UC,
           HV | HC | UC, DL | HV | HC | UC, HV | HC | CA | UC},
          kRadv, 0, 2);
    // GFX12 lists no uncached types.
    Check("RADV GFX12",
          {DL, DL, HV | HC, DL | HV | HC, DL | HV | HC, HV | HC | CA, HV | HC | CA}, 0b0101101, 0, 2);
    // Devices without the flags pick what they picked before.
    Check("NVIDIA", {0, DL, DL, HV | HC, HV | HC | CA, DL | HV | HC}, 0b111111, 2, 3);
    Check("Intel integrated", {DL | HV | HC, DL | HV | HC | CA}, 0b11, 0, 0);
    Check("Intel dedicated", {DL, HV | HC | CA, DL | HV | HC}, 0b111, 0, 1);
    // The only match is uncached: still used.
    Check("uncached only", {HV | HC, DL | UC}, 0b11, 1, 0);
    Check("image restricted to uncached", {DL, DL | UC}, 0b10, 1, 1);
    if (failures) {
        return 1;
    }
    std::puts("FidelityFX memory types: ok");
    return 0;
}
