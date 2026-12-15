#pragma once

#include "denoiser_history.h"

#include <NRD.h>
#include <plume_render_interface.h>

#include <iosfwd>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace mcla::gpu {

inline void ConfigureWorldAoReblur(nrd::ReblurSettings& settings) {
  settings.diffusePrepassBlurRadius = 0.0f;
  settings.minBlurRadius = 0.0f;
  // A radius of 8 biased a 0.6392 bounded-visibility fixture to 0.6122;
  // radius 2 kept it within 0.005 of the expected mean.
  settings.maxBlurRadius = 2.0f;
  settings.maxFastAccumulatedFrameNum = settings.maxAccumulatedFrameNum;
  settings.enableAntiFirefly = false;
}

// A skipped decision has no accumulation mode and should not be recorded.
[[nodiscard]] std::optional<nrd::AccumulationMode> NrdAccumulationModeFor(
    nrd::Denoiser denoiser, denoiser_history::Mode mode);

struct NrdApi {
  decltype(&nrd::GetLibraryDesc) get_library_desc = nullptr;
  decltype(&nrd::CreateInstance) create_instance = nullptr;
  decltype(&nrd::DestroyInstance) destroy_instance = nullptr;
  decltype(&nrd::GetInstanceDesc) get_instance_desc = nullptr;
  decltype(&nrd::SetCommonSettings) set_common_settings = nullptr;
  decltype(&nrd::SetDenoiserSettings) set_denoiser_settings = nullptr;
  decltype(&nrd::GetComputeDispatches) get_compute_dispatches = nullptr;
};

struct NrdPlane {
  plume::RenderTexture* texture = nullptr;
  const plume::RenderTextureView* view = nullptr;
};

struct NrdReferencePlanes {
  // Single-mip RGBA32 float images at resourceSize. Output must allow storage access.
  NrdPlane input;
  NrdPlane output;
};

struct NrdDiffusePlanes {
  // Storage-capable input. REBLUR clears motion on CLEAR_AND_RESTART and
  // binds it for read/write access in temporal stabilization.
  NrdPlane motion;
  NrdPlane normal_roughness;
  NrdPlane view_z;
  NrdPlane radiance_hit_distance;
  // Storage-capable image. REBLUR uses it as scratch before the final pass.
  NrdPlane output;
  // For REBLUR_DIFFUSE_SH the two preceding radiance planes are SH0.
  NrdPlane direction;
  NrdPlane output_direction;  // Storage-capable, like the SH0 output.
};

struct NrdSigmaPlanes {
  NrdPlane motion;
  NrdPlane normal_roughness;
  NrdPlane view_z;
  NrdPlane penumbra;
  // SIGMA reads its encoded output as history when stabilization is enabled.
  NrdPlane output;
};

struct NrdOcclusionPlanes {
  NrdPlane motion;
  NrdPlane normal_roughness;
  NrdPlane view_z;
  NrdPlane hit_distance;
  NrdPlane output;
};

struct NrdAllocationBytes {
  // Unpadded texture texel bytes or the requested buffer size.
  uint64_t logical = 0;
  // Allocator-reported allocation size in bytes, when a probe is supplied.
  std::optional<uint64_t> allocated;
};

struct NrdPoolBytes {
  NrdAllocationBytes permanent;
  NrdAllocationBytes transient;
};

struct NrdAllocationProbe {
  uint64_t (*texture)(const plume::RenderTexture&) = nullptr;
  uint64_t (*buffer)(const plume::RenderBuffer&) = nullptr;
};

struct NrdGpuTiming {
  struct Pass {
    std::string name;
    uint64_t nanoseconds;
  };
  std::vector<Pass> passes;
  uint64_t total_nanoseconds = 0;
};

struct NrdRecordOptions {
  // The caller may supply a lease for the external images and their views.
  std::shared_ptr<const void> planes;
  bool timestamps = false;
  // Test-only injection point inside pass preparation, after its bindings are populated.
  bool (*test_finish_pass)(void* context, uint32_t pass_index) = nullptr;
  void* test_context = nullptr;
};

class NrdDispatch {
  struct State;

 public:
  // The frame keeps its instance, pools, module and descriptor bindings alive.
  // Keep the device, frame and any unleased planes alive until the fence
  // completes. Record and submit on one queue in order. Resolve each recorded
  // frame by calling MarkSubmitted or discarding it before recording the next.
  class Frame {
   public:
    ~Frame();
    // Call once the queue accepts the command list. If submission fails, leave
    // it unmarked and discard the list before releasing this frame.
    void MarkSubmitted();
    NrdPlane output() const { return output_; }
    uint32_t dispatch_count() const;
    uint32_t same_layout_writes() const { return same_layout_writes_; }
    NrdPoolBytes pool_bytes() const;
    NrdAllocationBytes constant_upload_bytes() const { return upload_bytes_; }
    // Call after the submission's fence. The intervals cover each pass's
    // barriers and dispatch. Caller uploads and readbacks are outside them.
    std::optional<NrdGpuTiming> ReadTiming();

   private:
    friend class NrdDispatch;
    Frame();
    struct Pass;
    std::shared_ptr<State> state_;
    std::shared_ptr<const void> external_planes_;
    std::vector<Pass> passes_;
    std::unique_ptr<plume::RenderQueryPool> timestamps_;
    NrdAllocationBytes upload_bytes_;
    NrdPlane output_;
    uint32_t same_layout_writes_ = 0;
    bool awaiting_submission_ = false;
  };

  using InspectShader = bool (*)(const nrd::PipelineDesc&, const nrd::ComputeShaderDesc&);

  static std::unique_ptr<NrdDispatch> CreateReference(
      plume::RenderDevice& device, plume::RenderShaderFormat format, NrdApi api,
      std::shared_ptr<const void> module, uint16_t width, uint16_t height,
      const nrd::ReferenceSettings& settings, std::ostream* log = nullptr,
      InspectShader inspect_shader = nullptr);
  static std::unique_ptr<NrdDispatch> CreateDiffuse(
      plume::RenderDevice& device, plume::RenderShaderFormat format, NrdApi api,
      std::shared_ptr<const void> module, uint16_t width, uint16_t height,
      const nrd::ReblurSettings& settings, NrdAllocationProbe probe = {},
      std::ostream* log = nullptr, InspectShader inspect_shader = nullptr, bool spherical_harmonics = false);
  static std::unique_ptr<NrdDispatch> CreateSigma(
      plume::RenderDevice& device, plume::RenderShaderFormat format, NrdApi api,
      std::shared_ptr<const void> module, uint16_t width, uint16_t height,
      std::ostream* log = nullptr);
  static std::unique_ptr<NrdDispatch> CreateOcclusion(
      plume::RenderDevice& device, plume::RenderShaderFormat format, NrdApi api,
      std::shared_ptr<const void> module, uint16_t width, uint16_t height,
      const nrd::ReblurSettings& settings, std::ostream* log = nullptr);
  ~NrdDispatch();

  // Why the last Record call returned no frame, or null when it returned one. Points at text that lives as long as the program.
  const char* last_failure() const;
  // For a caller that turns a frame down before it reaches Record: the reason last_failure() reports until the next call.
  void NoteFailure(const char* reason);
  // Debug: while on, the descriptor set of the fourth dispatch of a record call is not made, as when the device's heap is full, so
  // the frame is refused with the reason of a full heap. For the fallback frame to be seen without filling a heap.
  void InjectSetFailure(bool on);

  // Failure records no NRD commands and returns no output. The caller owns the
  // input and output transitions outside NRD and rebinds its next compute pass.
  // If preparation fails after NRD accepts the settings, use CLEAR_AND_RESTART
  // on the next frame.
  // Dropping a recorded frame invalidates this dispatcher. Recreate it and
  // start with CLEAR_AND_RESTART. Recreate external textures whose tracked
  // states the discarded list changed, or restore their states before reuse.
  std::unique_ptr<Frame> Record(plume::RenderCommandList& list, const nrd::CommonSettings& common,
                                const NrdReferencePlanes& planes);
  std::unique_ptr<Frame> RecordDiffuse(plume::RenderCommandList& list, const nrd::CommonSettings& common,
                                      const NrdDiffusePlanes& planes, const NrdRecordOptions& options = {});
  std::unique_ptr<Frame> RecordSigma(plume::RenderCommandList& list, const nrd::CommonSettings& common,
                                    const nrd::SigmaSettings& settings, const NrdSigmaPlanes& planes,
                                    const NrdRecordOptions& options = {}, bool history_free = false);
  // The input and output planes carry normalized hit distance, not radiance.
  std::unique_ptr<Frame> RecordOcclusion(plume::RenderCommandList& list, const nrd::CommonSettings& common,
                                        const NrdOcclusionPlanes& planes, const NrdRecordOptions& options = {});

 private:
  struct ExternalPlanes;
  static std::unique_ptr<NrdDispatch> Create(
      plume::RenderDevice& device, plume::RenderShaderFormat format, NrdApi api,
      std::shared_ptr<const void> module, uint16_t width, uint16_t height,
      nrd::Denoiser denoiser, const void* settings, NrdAllocationProbe probe,
      std::ostream* log, InspectShader inspect_shader);
  std::unique_ptr<Frame> RecordPasses(plume::RenderCommandList& list, const nrd::CommonSettings& common,
                                    const ExternalPlanes& planes, const NrdRecordOptions& options,
                                    const void* denoiser_settings = nullptr, bool history_free = false);
  explicit NrdDispatch(std::shared_ptr<State> state);
  std::shared_ptr<State> state_;
};

}  // namespace mcla::gpu
