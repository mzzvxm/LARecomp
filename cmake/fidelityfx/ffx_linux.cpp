#include "ffx_linux_port.h"
#include "api/internal/ffx_backends.h"
#include "api/internal/ffx_message.h"
#include "backend/vk/ffx_vk.h"
#include "upscalers/fsr3/include/ffx_provider_fsr3upscale.h"
#include "upscalers/include/ffx_upscale.hpp"

namespace {
auto& Upscaler() { return ffxProvider_FSR3Upscale::GetInstance(); }

VkDeviceContext* Backend(const ffxApiHeader* desc) {
    for (; desc; desc = desc->pNext) {
        if (desc->type == FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK)
            return &reinterpret_cast<ffxCreateBackendVKDesc*>(const_cast<ffxApiHeader*>(desc))->deviceContext;
    }
    return nullptr;
}

bool Supported(const VkDeviceContext& vk) {
    if (!vk.vkDevice || !vk.vkPhysicalDevice || !vk.vkDeviceProcAddr || !FfxVulkanLoader()) return false;
    // Plume enables every supported core feature on the logical device.
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    FFX_VK(vkGetPhysicalDeviceFeatures2)(vk.vkPhysicalDevice, &features);
    return features.features.shaderStorageImageReadWithoutFormat &&
           features.features.shaderStorageImageWriteWithoutFormat;
}
}

ffxReturnCode_t CreateBackend(const ffxCreateContextDescHeader* desc, bool& found,
                             FfxInterface* iface, size_t contexts, Allocator& alloc) {
    auto* vk = Backend(desc);
    found = vk && Supported(*vk);
    if (!found) return FFX_API_RETURN_ERROR_PARAMETER;
    const auto size = ffxGetScratchMemorySizeVK(vk->vkPhysicalDevice, contexts);
    auto* scratch = alloc.alloc(size);
    if (!scratch) return FFX_API_RETURN_ERROR_MEMORY;
    if (ffxGetInterfaceVK(iface, ffxGetDeviceVK(vk), scratch, size, contexts) == FFX_OK)
        return FFX_API_RETURN_OK;
    alloc.dealloc(scratch);
    return FFX_API_RETURN_ERROR_RUNTIME_ERROR;
}
FfxErrorCode GetResourceSizeFromDescription(FfxDevice device, const FfxCreateResourceDescription* desc,
                                           uint64_t* bytes, uint64_t* alignment) {
    return ffxGetResourceSizeFromDescriptionVK(device, desc, bytes, alignment);
}
#define FFX_EXPORT __attribute__((visibility("default")))
FFX_EXPORT ffxReturnCode_t ffxCreateContext(ffxContext* ctx, ffxCreateContextDescHeader* desc,
                                          const ffxAllocationCallbacks* cb) {
    if (!ctx || !desc) return FFX_API_RETURN_ERROR_PARAMETER;
    *ctx = nullptr;
    if (desc->type != FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE) return FFX_API_RETURN_NO_PROVIDER;
    for (auto* next = desc->pNext; next; next = next->pNext) {
        if (next->type == FFX_API_DESC_TYPE_OVERRIDE_VERSION &&
            reinterpret_cast<const ffxOverrideVersion*>(next)->versionId != Upscaler().GetId())
            return FFX_API_RETURN_NO_PROVIDER;
    }
    auto* device = Backend(desc);
    if (!device || !Supported(*device)) return FFX_API_RETURN_ERROR_PARAMETER;
    Allocator alloc{cb};
    return Upscaler().CreateContext(ctx, desc, alloc);
}
FFX_EXPORT ffxReturnCode_t ffxDestroyContext(ffxContext* ctx, const ffxAllocationCallbacks* cb) {
    if (!ctx || !*ctx) return FFX_API_RETURN_ERROR_PARAMETER;
    Allocator alloc{cb};
    const auto status = Upscaler().DestroyContext(ctx, alloc);
    if (status == FFX_API_RETURN_OK) *ctx = nullptr;
    return status;
}

FFX_EXPORT ffxReturnCode_t ffxConfigure(ffxContext* ctx, const ffxConfigureDescHeader* desc) {
    if (!desc) return FFX_API_RETURN_ERROR_PARAMETER;
    if (auto* debug = ffx::DynamicCast<ffxConfigureDescGlobalDebug>(desc)) {
        ffxSetPrintMessageCallback(reinterpret_cast<ffxMessageCallback>(debug->fpMessage), debug->debugLevel);
        return FFX_API_RETURN_OK;
    }
    return ctx && *ctx ? Upscaler().Configure(ctx, desc) : FFX_API_RETURN_ERROR_PARAMETER;
}

FFX_EXPORT ffxReturnCode_t ffxQuery(ffxContext* ctx, ffxQueryDescHeader* desc) {
    if (!desc || (ctx && !*ctx)) return FFX_API_RETURN_ERROR_PARAMETER;
    if (auto* versions = ffx::DynamicCast<ffxQueryDescGetVersions>(desc)) {
        if (!versions->outputCount) return FFX_API_RETURN_ERROR_PARAMETER;
        const bool available = versions->createDescType == FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE &&
            (!versions->device || Supported(*static_cast<const VkDeviceContext*>(versions->device)));
        if (available && *versions->outputCount) {
            if (versions->versionIds) versions->versionIds[0] = Upscaler().GetId();
            if (versions->versionNames) versions->versionNames[0] = Upscaler().GetVersionName();
        }
        *versions->outputCount = available ? 1 : 0;
        return FFX_API_RETURN_OK;
    }
    if (auto* version = ffx::DynamicCast<ffxQueryGetProviderVersion>(desc)) {
        if (!ctx) return FFX_API_RETURN_ERROR_PARAMETER;
        version->versionId = Upscaler().GetId();
        version->versionName = Upscaler().GetVersionName();
        return FFX_API_RETURN_OK;
    }
    if (auto* memory = ffx::DynamicCast<ffxQueryDescUpscaleGetGPUMemoryUsageV2>(desc))
        if (!memory->device || !Supported(*static_cast<const VkDeviceContext*>(memory->device)))
            return FFX_API_RETURN_ERROR_PARAMETER;
    if (!Upscaler().CanProvide(desc->type)) return FFX_API_RETURN_NO_PROVIDER;
    return Upscaler().Query(ctx, desc);
}
FFX_EXPORT ffxReturnCode_t ffxDispatch(ffxContext* ctx, const ffxDispatchDescHeader* desc) {
    return ctx && *ctx && desc ? Upscaler().Dispatch(ctx, desc) : FFX_API_RETURN_ERROR_PARAMETER;
}
