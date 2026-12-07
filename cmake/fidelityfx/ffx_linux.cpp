#include "ffx_linux_port.h"
#include "api/internal/ffx_backends.h"
#include "backend/vk/ffx_vk.h"
#include "framegeneration/fsr3/include/ffx_provider_fsr3framegeneration.h"
#include "framegeneration/include/ffx_framegeneration.hpp"
#include "upscalers/fsr3/include/ffx_provider_fsr3upscale.h"
#include "upscalers/include/ffx_upscale.hpp"

namespace {
ffxProvider* Provider(ffxStructType_t type) {
    for (ffxProvider* provider : {static_cast<ffxProvider*>(&ffxProvider_FSR3Upscale::GetInstance()),
                                  static_cast<ffxProvider*>(&ffxProvider_Fsr3FrameGeneration::GetInstance())})
        if (provider->CanProvide(type)) return provider;
    return nullptr;
}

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
    if (desc->type != FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE &&
        desc->type != FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION) return FFX_API_RETURN_NO_PROVIDER;
    auto* provider = Provider(desc->type);
    bool version_ok = desc->type == FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    for (auto* next = desc->pNext; next; next = next->pNext) {
        if (next->type == FFX_API_DESC_TYPE_OVERRIDE_VERSION &&
            reinterpret_cast<const ffxOverrideVersion*>(next)->versionId != provider->GetId())
            return FFX_API_RETURN_NO_PROVIDER;
        if (auto* version = ffx::DynamicCast<ffxCreateContextDescFrameGenerationVersion>(next))
            version_ok = version->version == FFX_FRAMEGENERATION_VERSION;
    }
    auto* device = Backend(desc);
    if (!version_ok || !device || !Supported(*device)) return FFX_API_RETURN_ERROR_PARAMETER;
    Allocator alloc{cb};
    return provider->CreateContext(ctx, desc, alloc);
}
FFX_EXPORT ffxReturnCode_t ffxDestroyContext(ffxContext* ctx, const ffxAllocationCallbacks* cb) {
    if (!ctx || !*ctx) return FFX_API_RETURN_ERROR_PARAMETER;
    Allocator alloc{cb};
    const auto status = GetAssociatedProvider(*ctx)->DestroyContext(ctx, alloc);
    if (status == FFX_API_RETURN_OK) *ctx = nullptr;
    return status;
}

FFX_EXPORT ffxReturnCode_t ffxConfigure(ffxContext* ctx, const ffxConfigureDescHeader* desc) {
    if (!desc) return FFX_API_RETURN_ERROR_PARAMETER;
    // AMD's global message printer is inactive on Linux. Both effects can configure it concurrently.
    if (ffx::DynamicCast<ffxConfigureDescGlobalDebug>(desc)) return FFX_API_RETURN_OK;
    return ctx && *ctx ? GetAssociatedProvider(*ctx)->Configure(ctx, desc) : FFX_API_RETURN_ERROR_PARAMETER;
}

FFX_EXPORT ffxReturnCode_t ffxQuery(ffxContext* ctx, ffxQueryDescHeader* desc) {
    if (!desc || (ctx && !*ctx)) return FFX_API_RETURN_ERROR_PARAMETER;
    if (auto* versions = ffx::DynamicCast<ffxQueryDescGetVersions>(desc)) {
        if (!versions->outputCount) return FFX_API_RETURN_ERROR_PARAMETER;
        auto* provider = Provider(versions->createDescType);
        const bool available = provider &&
            (!versions->device || Supported(*static_cast<const VkDeviceContext*>(versions->device)));
        if (available && *versions->outputCount) {
            if (versions->versionIds) versions->versionIds[0] = provider->GetId();
            if (versions->versionNames) versions->versionNames[0] = provider->GetVersionName();
        }
        *versions->outputCount = available ? 1 : 0;
        return FFX_API_RETURN_OK;
    }
    if (auto* version = ffx::DynamicCast<ffxQueryGetProviderVersion>(desc)) {
        if (!ctx) return FFX_API_RETURN_ERROR_PARAMETER;
        auto* provider = GetAssociatedProvider(*ctx);
        version->versionId = provider->GetId();
        version->versionName = provider->GetVersionName();
        return FFX_API_RETURN_OK;
    }
    if (auto* memory = ffx::DynamicCast<ffxQueryDescUpscaleGetGPUMemoryUsageV2>(desc))
        if (!memory->device || !Supported(*static_cast<const VkDeviceContext*>(memory->device)))
            return FFX_API_RETURN_ERROR_PARAMETER;
    if (auto* memory = ffx::DynamicCast<ffxQueryDescFrameGenerationGetGPUMemoryUsageV2>(desc))
        if (!memory->device || !Supported(*static_cast<const VkDeviceContext*>(memory->device)))
            return FFX_API_RETURN_ERROR_PARAMETER;
    auto* provider = ctx ? GetAssociatedProvider(*ctx) : Provider(desc->type);
    return provider && provider->CanProvide(desc->type) ? provider->Query(ctx, desc) : FFX_API_RETURN_NO_PROVIDER;
}
FFX_EXPORT ffxReturnCode_t ffxDispatch(ffxContext* ctx, const ffxDispatchDescHeader* desc) {
    return ctx && *ctx && desc ? GetAssociatedProvider(*ctx)->Dispatch(ctx, desc) : FFX_API_RETURN_ERROR_PARAMETER;
}
