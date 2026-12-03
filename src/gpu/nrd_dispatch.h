#pragma once

#include <NRD.h>
#include <plume_render_interface.h>

#include <iosfwd>
#include <memory>
#include <vector>

namespace mcla::gpu {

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

class NrdDispatch {
 public:
  // Keep this object, the returned frame and the supplied planes alive until the
  // recording's fence completes. Submit successful recordings in recording order.
  class Frame {
   public:
    ~Frame();
    NrdPlane output() const { return output_; }

   private:
    friend class NrdDispatch;
    Frame();
    struct Pass;
    std::vector<Pass> passes_;
    NrdPlane output_;
  };

  using InspectShader = bool (*)(const nrd::PipelineDesc&, const nrd::ComputeShaderDesc&);

  static std::unique_ptr<NrdDispatch> CreateReference(
      plume::RenderDevice& device, plume::RenderShaderFormat format, NrdApi api,
      std::shared_ptr<const void> module, uint16_t width, uint16_t height,
      const nrd::ReferenceSettings& settings, std::ostream* log = nullptr,
      InspectShader inspect_shader = nullptr);
  ~NrdDispatch();

  // Failure records no NRD commands and returns no output. The caller owns the
  // input and output transitions outside NRD and rebinds its next compute pass.
  std::unique_ptr<Frame> Record(plume::RenderCommandList& list, const nrd::CommonSettings& common,
                                const NrdReferencePlanes& planes);

 private:
  struct State;
  explicit NrdDispatch(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};

}  // namespace mcla::gpu
