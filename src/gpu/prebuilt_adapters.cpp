// Provide the public renderer's link interface when a local SDK is absent.
#if !defined(LARECOMP_HAS_DLSS)
#define LARECOMP_STUB_DLSS
#define LARECOMP_HAS_DLSS 1
#if defined(__linux__)
#define LARECOMP_DLSS_NGX 1
#endif
#endif
#if defined(_WIN32) && !defined(LARECOMP_HAS_RAY_REGEN)
#define LARECOMP_STUB_RAY_REGEN
#define LARECOMP_HAS_RAY_REGEN 1
#endif

#include "frame_generation.h"
#include "ray_regen.h"
#include "temporal_dlss.h"

namespace mcla::gpu {

#ifndef LARECOMP_HAS_FFX_FG
std::unique_ptr<FrameGenerationBackend> MakeFfxFrameGeneration() { return nullptr; }
#endif

#ifdef LARECOMP_STUB_DLSS
namespace dlss {
void BeforeDevice(Backend, const std::string&) {}
void* VulkanInstanceProcAddr() { return nullptr; }
void AbandonVulkanHook(const std::string&) {}
bool SwapChainUpgradePending() { return false; }
bool UpgradeSwapChain(void**) { return false; }
void SwapChainRecreated() {}

RayReconstructionFacts GetRayReconstructionFacts() {
  RayReconstructionFacts facts;
  facts.queried = true;
  facts.why = "this build has no DLSS";
  return facts;
}
#if defined(LARECOMP_DLSS_NGX)
bool NgxRayReconstructionFilesPresent(const std::filesystem::path&) { return false; }
#endif
FrameGenerationFacts GetFrameGenerationFacts() {
  FrameGenerationFacts facts;
  facts.queried = true;
  facts.why = "this build has no DLSS";
  return facts;
}
bool FrameGenerationFilesPresent(std::string* missing) {
  if (missing) *missing = "this build has no DLSS";
  return false;
}
LoadResult LoadFrameGeneration(bool, std::string*) { return LoadResult::kFailed; }
bool UpgradeFactory(void**) { return false; }
void NoteSwapChainProxied(bool) {}
bool SetFrameGenerationOptions(const FrameGenerationOptions&, std::string*, bool*) { return false; }
bool TagFrameGeneration(void*, const FrameGenerationInputs&, std::string*, bool*) { return false; }
bool ReadFrameGenerationState(FrameGenerationState*, bool, std::string*, bool*) { return false; }
void ShutdownFrameGeneration() {}

namespace reflex {
bool Available() { return false; }
ReflexModeResult SetMode(bool, bool, std::string*) { return ReflexModeResult::kRefused; }
bool Sleep(uint32_t) { return false; }
void SetMarker(ReflexMarker, uint32_t) {}
}  // namespace reflex
}  // namespace dlss
#endif

#ifdef LARECOMP_STUB_RAY_REGEN
namespace rayregen {
struct RayRegen::Impl {};
RayRegen::RayRegen() = default;
RayRegen::~RayRegen() = default;
void RayRegen::Probe(Device&, FrameRing&) {}
void RayRegen::Request(uint32_t, uint32_t, uint32_t, Site) {}
bool RayRegen::Ready(uint32_t, uint32_t, uint32_t, Site) { return false; }
bool RayRegen::Dispatch(plume::RenderCommandList*, const DispatchFrame&, Site) { return false; }
void RayRegen::Shutdown() {}
Published Current() { return {}; }
RayRegen& Instance() {
  static RayRegen runtime;
  return runtime;
}
void StartIfWanted(Device&, FrameRing&) {}
void ProbeNow(Device&, FrameRing&) {}
void StopAll() {}
}  // namespace rayregen
#endif

}  // namespace mcla::gpu
