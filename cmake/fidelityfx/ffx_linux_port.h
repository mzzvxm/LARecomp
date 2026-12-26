#pragma once
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <dlfcn.h>
#include <iterator>
#include <locale>
#include <mutex>
#include <vulkan/vulkan.h>

#include "ffx_memory_types.h"

#define _countof std::size
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define FFX_UNUSED(x) ((void)(x))
inline void wcscpy_s(wchar_t* dest, size_t count, const wchar_t* src) {
    std::swprintf(dest, count, L"%ls", src);
}
template<size_t N> void wcscpy_s(wchar_t (&dest)[N], const wchar_t* src) {
    wcscpy_s(dest, N, src);
}
inline void strcpy_s(char* dest, size_t count, const char* src) {
    std::snprintf(dest, count, "%s", src);
}

inline void* FfxVulkanLoader() {
    static auto* loader = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    return loader;
}
// The host uses volk, whose vk* globals are pointers. Resolve the loader's functions privately.
#define FFX_VK(name) ([] { \
    static const auto call = reinterpret_cast<PFN_##name>(dlsym(FfxVulkanLoader(), #name)); \
    return call; \
}())
