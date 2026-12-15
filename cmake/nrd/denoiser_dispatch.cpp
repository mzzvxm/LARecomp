#include "local_export.h"
#include "nrd_bounce_api.h"
#include "nrd_dispatch.h"
#include "nrd_occlusion_api.h"
#include "nrd_sigma_api.h"

#include <algorithm>

namespace mcla::gpu {
namespace {
constexpr NrdApi kApi{nrd::GetLibraryDesc, nrd::CreateInstance, nrd::DestroyInstance, nrd::GetInstanceDesc,
                      nrd::SetCommonSettings, nrd::SetDenoiserSettings, nrd::GetComputeDispatches};

void* Create(plume::RenderDevice& device, const NrdBounceConfig& config) noexcept try {
  const auto format = config.spirv ? plume::RenderShaderFormat::SPIRV : plume::RenderShaderFormat::DXIL;
  nrd::ReblurSettings settings;
  settings.hitDistanceParameters = {config.hit_distance[0], config.hit_distance[1], config.hit_distance[2]};
  return NrdDispatch::CreateDiffuse(device, format, kApi, {}, config.width, config.height,
                                    settings, {}, nullptr, nullptr, config.spherical_harmonics).release();
} catch (...) {
  return nullptr;
}

nrd::CommonSettings CommonSettings(const NrdBounceFrame& frame) {
  nrd::CommonSettings settings;
  std::copy_n(frame.projection, 16, settings.viewToClipMatrix);
  std::copy_n(frame.view, 16, settings.worldToViewMatrix);
  std::copy_n(frame.previous_projection, 16, settings.viewToClipMatrixPrev);
  std::copy_n(frame.previous_view, 16, settings.worldToViewMatrixPrev);
  std::copy_n(frame.jitter, 2, settings.cameraJitter);
  std::copy_n(frame.previous_jitter, 2, settings.cameraJitterPrev);
  settings.resourceSize[0] = settings.rectSize[0] = frame.width;
  settings.resourceSize[1] = settings.rectSize[1] = frame.height;
  std::copy_n(settings.resourceSize, 2, settings.resourceSizePrev);
  std::copy_n(settings.rectSize, 2, settings.rectSizePrev);
  std::fill_n(settings.motionVectorScale, 3, 1.0f);
  settings.denoisingRange = 60000.0f;
  settings.timeDeltaBetweenFrames = frame.milliseconds;
  settings.frameIndex = frame.index;
  switch (frame.history) {
    case NrdBounceHistory::kContinue: break;
    case NrdBounceHistory::kRestart: settings.accumulationMode = nrd::AccumulationMode::RESTART; break;
    case NrdBounceHistory::kClearAndRestart: settings.accumulationMode = nrd::AccumulationMode::CLEAR_AND_RESTART; break;
  }
  return settings;
}

void* Record(void* instance, plume::RenderCommandList& list, const NrdBounceFrame& frame,
             const NrdBounceImage (&images)[7]) noexcept try {
  const auto plane = [&](size_t i) { return NrdPlane{images[i].texture, images[i].view}; };
  return static_cast<NrdDispatch*>(instance)->RecordDiffuse(list, CommonSettings(frame),
      {plane(0), plane(1), plane(2), plane(3), plane(4), plane(5), plane(6)}).release();
} catch (...) {
  return nullptr;
}

constexpr NrdBounceDispatchApi kDispatch{NRD_PLUME_ABI, Create, [](void* p) noexcept { delete static_cast<NrdDispatch*>(p); },
    Record, [](void* p) noexcept { static_cast<NrdDispatch::Frame*>(p)->MarkSubmitted(); },
    [](void* p) noexcept { delete static_cast<NrdDispatch::Frame*>(p); }};

void* CreateSigma(plume::RenderDevice& device, uint16_t width, uint16_t height, bool spirv) noexcept try {
  const auto format = spirv ? plume::RenderShaderFormat::SPIRV : plume::RenderShaderFormat::DXIL;
  return NrdDispatch::CreateSigma(device, format, kApi, {}, width, height).release();
} catch (...) {
  return nullptr;
}

template <bool HistoryFree>
void* RecordSigma(void* instance, plume::RenderCommandList& list, const NrdBounceFrame& frame,
                  const float (&to_light)[3], const NrdBounceImage (&images)[5]) noexcept try {
  if (!IsSigmaUnitDirection(to_light)) {
    static_cast<NrdDispatch*>(instance)->NoteFailure("light direction is not a unit vector");
    return nullptr;
  }
  nrd::SigmaSettings settings;
  if constexpr (HistoryFree) settings.maxStabilizedFrameNum = 0;
  std::copy_n(to_light, 3, settings.lightDirection);
  const auto plane = [&](size_t i) { return NrdPlane{images[i].texture, images[i].view}; };
  return static_cast<NrdDispatch*>(instance)->RecordSigma(list, CommonSettings(frame), settings,
      {plane(0), plane(1), plane(2), plane(3), plane(4)}, {}, HistoryFree).release();
} catch (...) {
  static_cast<NrdDispatch*>(instance)->NoteFailure("NRD recording threw an exception");
  return nullptr;
}

constexpr NrdSigmaDispatchApi kSigmaDispatch{NRD_PLUME_ABI, CreateSigma, kDispatch.destroy,
    RecordSigma<false>, kDispatch.submitted, kDispatch.release};

void* CreateOcclusion(plume::RenderDevice& device, const NrdBounceConfig& config) noexcept try {
  const auto format = config.spirv ? plume::RenderShaderFormat::SPIRV : plume::RenderShaderFormat::DXIL;
  nrd::ReblurSettings settings;
  settings.hitDistanceParameters = {config.hit_distance[0], config.hit_distance[1], config.hit_distance[2]};
  ConfigureWorldAoReblur(settings);
  return NrdDispatch::CreateOcclusion(device, format, kApi, {}, config.width, config.height, settings).release();
} catch (...) { return nullptr; }

void* RecordOcclusion(void* instance, plume::RenderCommandList& list, const NrdBounceFrame& frame,
                      const NrdBounceImage (&images)[5]) noexcept try {
  const auto plane = [&](size_t i) { return NrdPlane{images[i].texture, images[i].view}; };
  return static_cast<NrdDispatch*>(instance)->RecordOcclusion(list, CommonSettings(frame),
      {plane(0), plane(1), plane(2), plane(3), plane(4)}).release();
} catch (...) { return nullptr; }

constexpr NrdOcclusionDispatchApi kOcclusionDispatch{NRD_PLUME_ABI, CreateOcclusion, kDispatch.destroy,
    RecordOcclusion, kDispatch.submitted, kDispatch.release};
}  // namespace
}  // namespace mcla::gpu

NRD_LOCAL_EXPORT const mcla::gpu::NrdBounceDispatchApi* LarecompNrdBounceDispatchV1() noexcept {
  return &mcla::gpu::kDispatch;
}

NRD_LOCAL_EXPORT const mcla::gpu::NrdSigmaDispatchApi* LarecompNrdSigmaDispatchV1() noexcept {
  return &mcla::gpu::kSigmaDispatch;
}

NRD_LOCAL_EXPORT const mcla::gpu::NrdOcclusionDispatchApi* LarecompNrdOcclusionDispatchV1() noexcept {
  return &mcla::gpu::kOcclusionDispatch;
}

NRD_LOCAL_EXPORT const char* LarecompNrdSigmaFailureV1(void* instance) noexcept {
  return instance ? static_cast<mcla::gpu::NrdDispatch*>(instance)->last_failure() : nullptr;
}

NRD_LOCAL_EXPORT void LarecompNrdSigmaFaultV1(void* instance, uint32_t on) noexcept {
  if (instance) static_cast<mcla::gpu::NrdDispatch*>(instance)->InjectSetFailure(on != 0);
}

NRD_LOCAL_EXPORT void* LarecompNrdSigmaRecordHistoryFreeV1(void* instance, plume::RenderCommandList& list,
    const mcla::gpu::NrdBounceFrame& frame, const float (&to_light)[3],
    const mcla::gpu::NrdBounceImage (&images)[5]) noexcept {
  return mcla::gpu::RecordSigma<true>(instance, list, frame, to_light, images);
}
