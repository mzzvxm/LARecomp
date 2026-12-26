// How many images a Vulkan swap chain gets for what the renderer asks for (swap_chain_rules.h), made
// through Plume on a real driver, with the surface's limits reported as a window system reports them.
// Mesa on X11 says at least 3 and no upper bound (maxImageCount 0): the four buffers that Frame
// Generation needs on a card with one graphics queue must still be four there.
//
// Windows: the target larecomp_swap_chain_images_test, on a window that is never shown. Linux, with
// Mesa and no display (a headless surface stands in for the window's), from the repository's root:
//   g++ -std=c++20 -Ithirdparty/plume -Ithirdparty/plume/contrib/volk
//       -Ithirdparty/plume/contrib/Vulkan-Headers/include
//       -Ithirdparty/plume/contrib/VulkanMemoryAllocator/include
//       src/gpu/swap_chain_images_test.cpp thirdparty/plume/plume_vulkan.cpp -lX11 -ldl -o images && ./images
#include "swap_chain_rules.h"

#include <plume_vulkan.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#if !defined(_WIN32)
#include <X11/Xlib.h>
#include <dlfcn.h>
#endif

namespace {

struct Surface {
  const char* name;
  bool as_the_driver_says;
  uint32_t min_images;
  uint32_t max_images;  // 0: no upper bound
};

Surface g_surface{};
PFN_vkGetInstanceProcAddr g_loader = nullptr;
PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR g_capabilities = nullptr;

VKAPI_ATTR VkResult VKAPI_CALL Capabilities(VkPhysicalDevice device, VkSurfaceKHR surface,
                                            VkSurfaceCapabilitiesKHR* out) {
  const VkResult result = g_capabilities(device, surface, out);
  if (result == VK_SUCCESS && !g_surface.as_the_driver_says) {
    out->minImageCount = g_surface.min_images;
    out->maxImageCount = g_surface.max_images;
  }
  if (result == VK_SUCCESS) {
    g_surface.min_images = out->minImageCount;
    g_surface.max_images = out->maxImageCount;
  }
  return result;
}

#if !defined(_WIN32)
PFN_vkCreateInstance g_create_instance = nullptr;
VkInstance g_instance = VK_NULL_HANDLE;

VKAPI_ATTR VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo* info,
                                              const VkAllocationCallbacks* allocator, VkInstance* out) {
  std::vector<const char*> names(info->ppEnabledExtensionNames,
                                 info->ppEnabledExtensionNames + info->enabledExtensionCount);
  names.push_back(VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME);
  VkInstanceCreateInfo with_headless = *info;
  with_headless.ppEnabledExtensionNames = names.data();
  with_headless.enabledExtensionCount = uint32_t(names.size());
  const VkResult result = g_create_instance(&with_headless, allocator, out);
  g_instance = result == VK_SUCCESS ? *out : VK_NULL_HANDLE;
  return result;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateHeadlessSurface(VkInstance instance, const void*,
                                                     const VkAllocationCallbacks* allocator,
                                                     VkSurfaceKHR* out) {
  const auto create = reinterpret_cast<PFN_vkCreateHeadlessSurfaceEXT>(
      g_loader(instance, "vkCreateHeadlessSurfaceEXT"));
  VkHeadlessSurfaceCreateInfoEXT info{VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
  return create ? create(instance, &info, allocator, out) : VK_ERROR_EXTENSION_NOT_PRESENT;
}
#endif

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL Load(VkInstance instance, const char* name) {
  const PFN_vkVoidFunction real = g_loader(instance, name);
  if (!real) {
    return real;
  }
  if (std::strcmp(name, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR") == 0) {
    g_capabilities = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR>(real);
    return reinterpret_cast<PFN_vkVoidFunction>(&Capabilities);
  }
#if !defined(_WIN32)
  if (std::strcmp(name, "vkCreateInstance") == 0) {
    g_create_instance = reinterpret_cast<PFN_vkCreateInstance>(real);
    return reinterpret_cast<PFN_vkVoidFunction>(&CreateInstance);
  }
  if (std::strcmp(name, "vkCreateXlibSurfaceKHR") == 0) {
    return reinterpret_cast<PFN_vkVoidFunction>(&CreateHeadlessSurface);
  }
#endif
  return real;
}

}  // namespace

#if !defined(_WIN32)
// There is no X server here: the one question Plume asks about the window is answered by this.
extern "C" int XGetWindowAttributes(Display*, Window, XWindowAttributes* out) {
  out->width = 640;
  out->height = 360;
  return 1;
}
#endif

int main() {
#if defined(_WIN32)
  const HMODULE library = LoadLibraryW(L"vulkan-1.dll");
  g_loader = library ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(
                           reinterpret_cast<void*>(GetProcAddress(library, "vkGetInstanceProcAddr")))
                     : nullptr;
  const HWND window = CreateWindowExW(0, L"STATIC", L"swap chain images", WS_OVERLAPPEDWINDOW, 0, 0,
                                      640, 360, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  const plume::RenderWindow target = window;
#else
  void* library = dlopen("libvulkan.so.1", RTLD_NOW);
  g_loader = library ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr"))
                     : nullptr;
  // Never dereferenced: the surface is headless and XGetWindowAttributes is answered above.
  int stand_in = 0;
  const plume::RenderWindow target{reinterpret_cast<Display*>(&stand_in), 1};
#endif
  if (!g_loader) {
    std::printf("FAILED: no Vulkan loader\n");
    return 1;
  }
  plume::VulkanInterfaceHooks hooks;
  hooks.getInstanceProcAddr = &Load;
  const auto vulkan = plume::CreateVulkanInterface(hooks);
  const auto device = vulkan ? vulkan->createDevice("") : nullptr;
  const auto queue = device ? device->createCommandQueue(plume::RenderCommandListType::DIRECT) : nullptr;
  if (!queue) {
    std::printf("FAILED: no Vulkan device\n");
    return 1;
  }

  constexpr uint32_t kFrames = 2;  // frame.h kFramesInFlight
  // {name, as the driver says, minImageCount, maxImageCount}
  const Surface surfaces[] = {
      {"this driver", true, 0, 0},
      {"Mesa X11 (3, no upper bound)", false, 3, 0},
      {"Mesa Wayland (4, no upper bound)", false, 4, 0},
  };
  int checks = 0;
  int failed = 0;
  for (const Surface& surface : surfaces) {
    for (const bool holds_two : {false, true}) {
      g_surface = surface;
      const uint32_t asked = mcla::gpu::SwapChainBuffers(kFrames, holds_two);
      const auto chain = queue->createSwapChain(
          plume::RenderSwapChainDesc(target, plume::RenderFormat::B8G8R8A8_UNORM, asked));
      const bool made = chain && chain->resize();
      const uint32_t images = made ? chain->getTextureCount() : 0;
      const uint32_t expected = asked < g_surface.min_images ? g_surface.min_images
                                : g_surface.max_images && asked > g_surface.max_images
                                    ? g_surface.max_images
                                    : asked;
      ++checks;
      const bool ok = made && images == expected;
      failed += ok ? 0 : 1;
      std::printf("%s: %s, %s: limits %u..%u, asked %u, got %u images\n", ok ? "ok" : "FAILED",
                  surface.name, holds_two ? "frame generation on one queue" : "ordinary",
                  g_surface.min_images, g_surface.max_images, asked, images);
    }
  }
  std::printf("%d/%d checks passed\n", checks - failed, checks);
  return failed ? 1 : 0;
}
