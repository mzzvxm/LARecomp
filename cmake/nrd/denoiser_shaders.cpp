#include <cstdint>

#include "local_export.h"

#include "nrd_bounce_Pack_spirv.h"
#include "nrd_bounce_Resolve_spirv.h"
#include "nrd_bounce_ResolveMs_spirv.h"
#include "nrd_sigma_Pack_spirv.h"
#include "nrd_sigma_Resolve_spirv.h"
#include "nrd_sigma_PackLocal_spirv.h"
#include "nrd_sigma_ResolveLocal_spirv.h"
#include "nrd_occlusion_Pack_spirv.h"
#if defined(_WIN32)
#include "nrd_bounce_Pack_dxil.h"
#include "nrd_bounce_Resolve_dxil.h"
#include "nrd_bounce_ResolveMs_dxil.h"
#include "nrd_sigma_Pack_dxil.h"
#include "nrd_sigma_Resolve_dxil.h"
#include "nrd_sigma_PackLocal_dxil.h"
#include "nrd_sigma_ResolveLocal_dxil.h"
#include "nrd_occlusion_Pack_dxil.h"
#endif

NRD_LOCAL_EXPORT const void* LarecompNrdBounceShaderV1(
    uint32_t resolve, uint32_t spirv, uint32_t* bytes) noexcept {
  if (!bytes || resolve > 1 || spirv > 1) return nullptr;
  *bytes = 0;
#if defined(_WIN32)
  if (!spirv) {
    *bytes = resolve ? sizeof(nrd_bounce_Resolve_dxil) : sizeof(nrd_bounce_Pack_dxil);
    return resolve ? nrd_bounce_Resolve_dxil : nrd_bounce_Pack_dxil;
  }
#endif
  if (!spirv) return nullptr;
  *bytes = resolve ? sizeof(nrd_bounce_Resolve_spirv) : sizeof(nrd_bounce_Pack_spirv);
  return resolve ? nrd_bounce_Resolve_spirv : nrd_bounce_Pack_spirv;
}

NRD_LOCAL_EXPORT const void* LarecompNrdBounceShaderV2(
    uint32_t resolve, uint32_t spirv, uint32_t* bytes) noexcept {
  if (!bytes || resolve > 2 || spirv > 1) return nullptr;
  if (resolve < 2) return LarecompNrdBounceShaderV1(resolve, spirv, bytes);
  *bytes = 0;
#if defined(_WIN32)
  if (!spirv) {
    *bytes = sizeof(nrd_bounce_ResolveMs_dxil);
    return nrd_bounce_ResolveMs_dxil;
  }
#endif
  if (!spirv) return nullptr;
  *bytes = sizeof(nrd_bounce_ResolveMs_spirv);
  return nrd_bounce_ResolveMs_spirv;
}

NRD_LOCAL_EXPORT const void* LarecompNrdSigmaShaderV3(
    uint32_t resolve, uint32_t spirv, uint32_t* bytes) noexcept {
  if (!bytes || resolve > 1 || spirv > 1) return nullptr;
  *bytes = 0;
#if defined(_WIN32)
  if (!spirv) {
    *bytes = resolve ? sizeof(nrd_sigma_Resolve_dxil) : sizeof(nrd_sigma_Pack_dxil);
    return resolve ? nrd_sigma_Resolve_dxil : nrd_sigma_Pack_dxil;
  }
#endif
  if (!spirv) return nullptr;
  *bytes = resolve ? sizeof(nrd_sigma_Resolve_spirv) : sizeof(nrd_sigma_Pack_spirv);
  return resolve ? nrd_sigma_Resolve_spirv : nrd_sigma_Pack_spirv;
}

NRD_LOCAL_EXPORT const void* LarecompNrdLocalSigmaShaderV3(
    uint32_t resolve, uint32_t spirv, uint32_t* bytes) noexcept {
  if (!bytes || resolve > 1 || spirv > 1) return nullptr;
  *bytes = 0;
#if defined(_WIN32)
  if (!spirv) {
    *bytes = resolve ? sizeof(nrd_sigma_ResolveLocal_dxil) : sizeof(nrd_sigma_PackLocal_dxil);
    return resolve ? nrd_sigma_ResolveLocal_dxil : nrd_sigma_PackLocal_dxil;
  }
#endif
  if (!spirv) return nullptr;
  *bytes = resolve ? sizeof(nrd_sigma_ResolveLocal_spirv) : sizeof(nrd_sigma_PackLocal_spirv);
  return resolve ? nrd_sigma_ResolveLocal_spirv : nrd_sigma_PackLocal_spirv;
}

NRD_LOCAL_EXPORT const void* LarecompNrdOcclusionShaderV1(uint32_t spirv, uint32_t* bytes) noexcept {
  if (!bytes || spirv > 1) return nullptr;
#if defined(_WIN32)
  if (!spirv) { *bytes = sizeof(nrd_occlusion_Pack_dxil); return nrd_occlusion_Pack_dxil; }
#endif
  if (!spirv) { *bytes = 0; return nullptr; }
  *bytes = sizeof(nrd_occlusion_Pack_spirv);
  return nrd_occlusion_Pack_spirv;
}
