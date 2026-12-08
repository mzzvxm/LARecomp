#include <cstdint>

#include "nrd_bounce_Pack_spirv.h"
#include "nrd_bounce_Resolve_spirv.h"
#include "nrd_sigma_Pack_spirv.h"
#include "nrd_sigma_Resolve_spirv.h"
#if defined(_WIN32)
#include "nrd_bounce_Pack_dxil.h"
#include "nrd_bounce_Resolve_dxil.h"
#include "nrd_sigma_Pack_dxil.h"
#include "nrd_sigma_Resolve_dxil.h"
#define NRD_LOCAL_EXPORT __declspec(dllexport)
#else
#define NRD_LOCAL_EXPORT __attribute__((visibility("default")))
#endif

extern "C" NRD_LOCAL_EXPORT const void* LarecompNrdBounceShaderV1(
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

extern "C" NRD_LOCAL_EXPORT const void* LarecompNrdSigmaShaderV1(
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
