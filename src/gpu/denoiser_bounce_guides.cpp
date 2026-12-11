#include "denoiser_bounce_guides.h"

#include <algorithm>

#include "backend.h"
#include "device.h"
#include "frame.h"

#if defined(LARECOMP_GPU_HAS_D3D12)
#include "denoiser_bounce_guides_cs.hlsl.dxil.h"
#include "denoiser_bounce_live_guides_cs.hlsl.dxil.h"
#include "denoiser_city_sun_guides_cs.hlsl.dxil.h"
#include "denoiser_world_ao_guides_cs.hlsl.dxil.h"
#endif
#if defined(LARECOMP_GPU_HAS_VULKAN)
#include "denoiser_bounce_guides_cs.hlsl.spirv.h"
#include "denoiser_bounce_live_guides_cs.hlsl.spirv.h"
#include "denoiser_city_sun_guides_cs.hlsl.spirv.h"
#include "denoiser_world_ao_guides_cs.hlsl.spirv.h"
#endif

namespace mcla::gpu::denoiser_capture {
namespace {

using Format = plume::RenderFormat;
using Layout = plume::RenderTextureLayout;
namespace Stage = plume::RenderBarrierStage;

constexpr std::array kFormats{Format::R16G16B16A16_FLOAT, Format::R32_UINT, Format::R32_FLOAT};
constexpr std::array kNames{"bounce motion guide", "bounce packed normal guide", "bounce view Z guide"};

struct Push {
  float previous_view[3][4]{};
  float world_axes[3][4]{};
  float current_ray[4]{};
  float previous_lens[4]{};
};
static_assert(sizeof(Push) == 128);

Push GuideConstants(const GuideFrame& frame) {
  Push push;
  const auto& current = frame.current;
  const auto& previous = frame.previous;
  const auto& cv = current.camera.world_to_view;
  const auto& pv = previous.camera.world_to_view;
  for (size_t row = 0; row < 3; ++row) {
    for (size_t axis = 0; axis < 3; ++axis) {
      push.world_axes[row][axis] = cv[axis * 4 + row];
      for (size_t k = 0; k < 3; ++k) {
        push.previous_view[row][axis] += pv[k * 4 + row] * cv[k * 4 + axis];
      }
      push.previous_view[row][3] += pv[axis * 4 + row] * (current.position[axis] - previous.position[axis]);
    }
  }
  const auto& cp = current.camera.view_to_clip;
  const auto& pp = previous.camera.view_to_clip;
  const auto& jitter = *current.camera.jitter;
  const float jx = jitter[0] / float(current.valid.width);
  const float jy = jitter[1] / float(current.valid.height);
  push.world_axes[0][3] = jx;
  push.world_axes[1][3] = jy;
  push.current_ray[0] = 1.0f / cp[0];
  push.current_ray[1] = 1.0f / cp[5];
  push.current_ray[2] = (2.0f * jx - cp[8]) / cp[0];
  push.current_ray[3] = (-2.0f * jy - cp[9]) / cp[5];
  push.previous_lens[0] = pp[0];
  push.previous_lens[1] = pp[5];
  push.previous_lens[2] = pp[8];
  push.previous_lens[3] = pp[9];
  return push;
}

}  // namespace

GuideView MakeBounceGuideView(Camera source, const float position[3], Rect render,
                              Rect grid, uint32_t step) {
  // Pixel p on the bounce grid takes render sample p * step + 0.5. Express
  // those sample positions at the grid's pixel centers, keeping clip Z/W.
  const float stride = float(step);
  const float sx = float(render.width) / (stride * float(grid.width));
  const float sy = float(render.height) / (stride * float(grid.height));
  const float center_shift = 1.0f - 1.0f / stride;
  auto& projection = source.view_to_clip;
  // Bounce reconstruction uses the field-of-view ray with clip W equal to
  // view Z. Remove the translation roundoff from recovering the camera lens.
  projection[11] = 1.0f;
  projection[15] = 0.0f;
  projection[0] *= sx;
  projection[5] *= sy;
  projection[8] += sx - 1.0f + center_shift / float(grid.width);
  projection[9] += 1.0f - sy - center_shift / float(grid.height);
  const auto raster_shift = source.jitter.value_or(std::array<float, 2>{});
  // A positive raster shift means the fixed pixel sampled farther left/up.
  source.jitter = GuideJitter(raster_shift, step);
  return {source, {position[0], position[1], position[2]}, grid, grid};
}

const std::array<PlaneType, 3>& BounceGuidePass::PlaneTypes() {
  using namespace std::string_view_literals;
  static constexpr std::array motion{"dU"sv, "dV"sv, "dZ"sv, "unused"sv};
  static constexpr std::array motion_units{"uv"sv, "uv"sv, "m"sv, "1"sv};
  static constexpr std::array motion_spaces{"screen_x"sv, "screen_y_down"sv, "view_axis"sv, "none"sv};
  static constexpr std::array packed{"bits"sv}, bits{"1"sv}, world{"world"sv};
  static constexpr std::array z{"Z"sv}, metres{"m"sv}, view{"view_axis"sv};
  static constexpr auto valid = "bounce.view_depth Z > 0"sv;
  static constexpr std::array<PlaneType, 3> types{{
      {"bounce.guide_motion", "f16", 8, motion, motion_units, motion_spaces,
       "previous minus current unjittered UV and same-point positive-ahead view Z; zero for skipped pixels", valid},
      {"bounce.guide_normal_roughness", "u32", 4, packed, bits, world,
       "RGB10A2_UNORM bit pattern; rotated octahedral XY, linear roughness with normal Z sign, material zero", valid},
      {"bounce.guide_view_z", "f32", 4, z, metres, view,
       "signed linear view-axis Z, positive ahead; finite 65504 for skipped pixels", valid},
  }};
  return types;
}

bool BounceGuidePass::EnsurePipeline() {
  if (pipeline_) return true;
  bindings_.begin();
  slots_[0] = bindings_.addTexture(0);
  slots_[1] = bindings_.addTexture(1);
  slots_[2] = bindings_.addReadWriteTexture(2);
  slots_[3] = bindings_.addReadWriteTexture(3);
  slots_[4] = bindings_.addReadWriteTexture(4);
  if (mode_ == Mode::kWorldAo) {
    slots_[5] = bindings_.addTexture(5);
    slots_[6] = bindings_.addTexture(6);
    slots_[7] = bindings_.addTexture(7);
  }
  bindings_.end();
  plume::RenderPipelineLayoutBuilder layout;
  layout.begin(false, false);
  layout.addDescriptorSet(bindings_);
  layout.addPushConstant(0, 1, sizeof(Push), plume::RenderShaderStageFlag::COMPUTE);
  layout.end();
  layout_ = device_.CreatePipelineLayout(layout, "bounce guide layout");
  if (!layout_) return false;

#if defined(LARECOMP_GPU_HAS_D3D12)
  if (ActiveBackend() == Backend::kD3D12) {
    const auto shader = mode_ == Mode::kWorldAo ? device_.CreateShader(g_denoiser_world_ao_guides_cs_dxil,
        sizeof(g_denoiser_world_ao_guides_cs_dxil), "main", "world AO guides")
        : mode_ == Mode::kCitySun ? device_.CreateShader(g_denoiser_city_sun_guides_cs_dxil,
        sizeof(g_denoiser_city_sun_guides_cs_dxil), "main", "city sun guides")
        : mode_ == Mode::kBounce ? device_.CreateShader(g_denoiser_bounce_live_guides_cs_dxil,
        sizeof(g_denoiser_bounce_live_guides_cs_dxil), "main", "live bounce guides")
        : device_.CreateShader(g_denoiser_bounce_guides_cs_dxil,
            sizeof(g_denoiser_bounce_guides_cs_dxil), "main", "bounce guides");
    if (shader) pipeline_ = device_.CreateComputePipeline({layout_.get(), shader.get(), 8, 8, 1}, "bounce guides");
    return bool(pipeline_);
  }
#endif
#if defined(LARECOMP_GPU_HAS_VULKAN)
  const auto shader = mode_ == Mode::kWorldAo ? device_.CreateShader(g_denoiser_world_ao_guides_cs_spirv,
      sizeof(g_denoiser_world_ao_guides_cs_spirv), "main", "world AO guides")
      : mode_ == Mode::kCitySun ? device_.CreateShader(g_denoiser_city_sun_guides_cs_spirv,
      sizeof(g_denoiser_city_sun_guides_cs_spirv), "main", "city sun guides")
      : mode_ == Mode::kBounce ? device_.CreateShader(g_denoiser_bounce_live_guides_cs_spirv,
      sizeof(g_denoiser_bounce_live_guides_cs_spirv), "main", "live bounce guides")
      : device_.CreateShader(g_denoiser_bounce_guides_cs_spirv,
          sizeof(g_denoiser_bounce_guides_cs_spirv), "main", "bounce guides");
  if (shader) pipeline_ = device_.CreateComputePipeline({layout_.get(), shader.get(), 8, 8, 1}, "bounce guides");
#endif
  return bool(pipeline_);
}

bool BounceGuidePass::EnsureImages(FrameRing& frames, Rect grid) {
  if (images_.back().view && images_.back().width == grid.width && images_.back().height == grid.height) return true;
  constexpr auto flags = plume::RenderTextureFlag::STORAGE | plume::RenderTextureFlag::UNORDERED_ACCESS;
  std::array<HostImage, 3> next;
  for (size_t i = 0; i < next.size(); ++i) {
    auto& image = next[i];
    image.width = grid.width;
    image.height = grid.height;
    image.format = mode_ != Mode::kCapture && i == 1 ? Format::R10G10B10A2_UNORM : kFormats[i];
    image.flags = flags;
    image.texture = device_.CreateTexture(plume::RenderTextureDesc::Texture2D(grid.width, grid.height, 1, image.format, flags), kNames[i]);
    if (!image.texture) return false;
    image.view = device_.CreateTextureView(*image.texture, plume::RenderTextureViewDesc::Texture2D(image.format), kNames[i]);
    if (!image.view) return false;
  }
  if (images_.front().view) frames.Retire(std::make_unique<decltype(images_)>(std::move(images_)));
  images_ = std::move(next);
  return true;
}

bool BounceGuidePass::Record(plume::RenderCommandList& list, FrameRing& frames,
                             const GuideFrame& view, const HostImage& depth, const HostImage& normal,
                             const WorldAoInputs* world_ao) {
  if ((mode_ == Mode::kWorldAo) != bool(world_ao) || (world_ao && !world_ao->step) ||
      !EnsurePipeline() || !EnsureImages(frames, view.current.resource)) return false;
  auto set = device_.CreateDescriptorSet(bindings_, world_ao ? 8 : 5, 0, "bounce guide set");
  if (!set) return false;
  set->setTexture(slots_[0], depth.texture.get(), Layout::SHADER_READ, depth.view.get());
  set->setTexture(slots_[1], normal.texture.get(), Layout::SHADER_READ, normal.view.get());
  if (world_ao) {
    const auto& vehicles = world_ao->vehicles ? *world_ao->vehicles : normal;
    set->setTexture(slots_[5], world_ao->receivers.texture.get(), Layout::SHADER_READ, world_ao->receivers.view.get());
    set->setTexture(slots_[6], vehicles.texture.get(), Layout::SHADER_READ, vehicles.view.get());
    set->setTexture(slots_[7], world_ao->full_depth.texture.get(), Layout::SHADER_READ, world_ao->full_depth.view.get());
    const plume::RenderTextureBarrier extra[] = {{world_ao->receivers.texture.get(), Layout::SHADER_READ},
                                                  {vehicles.texture.get(), Layout::SHADER_READ},
                                                  {world_ao->full_depth.texture.get(), Layout::SHADER_READ}};
    list.barriers(Stage::COMPUTE, extra, 3);
  }
  const std::array writes{
      plume::RenderTextureBarrier{depth.texture.get(), Layout::SHADER_READ},
      plume::RenderTextureBarrier{normal.texture.get(), Layout::SHADER_READ},
      plume::RenderTextureBarrier{images_[0].texture.get(), Layout::GENERAL},
      plume::RenderTextureBarrier{images_[1].texture.get(), Layout::GENERAL},
      plume::RenderTextureBarrier{images_[2].texture.get(), Layout::GENERAL},
  };
  list.barriers(Stage::COMPUTE, writes.data(), uint32_t(writes.size()));
  for (size_t i = 0; i < images_.size(); ++i) {
    auto& image = images_[i];
    image.layout = Layout::GENERAL;
    set->setTexture(slots_[i + 2], image.texture.get(), image.layout, image.view.get());
  }
  list.setComputePipelineLayout(layout_.get());
  list.setComputeDescriptorSet(set.get(), 0);
  list.setPipeline(pipeline_.get());
  Push push = GuideConstants(view);
  if (world_ao) push.world_axes[2][3] = (world_ao->vehicles ? 1.0f : -1.0f) * float(world_ao->step);
  list.setComputePushConstants(0, &push, 0, sizeof(push));
  list.dispatch((depth.width + 7) / 8, (depth.height + 7) / 8, 1);
  const plume::RenderTextureBarrier restore[] = {{depth.texture.get(), depth.layout}, {normal.texture.get(), normal.layout}};
  list.barriers(Stage::COMPUTE, restore, 2);
  if (world_ao) {
    const auto& vehicles = world_ao->vehicles ? *world_ao->vehicles : normal;
    const plume::RenderTextureBarrier extra[] = {{world_ao->receivers.texture.get(), world_ao->receivers.layout},
                                                  {vehicles.texture.get(), vehicles.layout},
                                                  {world_ao->full_depth.texture.get(), world_ao->full_depth.layout}};
    list.barriers(Stage::COMPUTE, extra, 3);
  }
  frames.Retire(std::move(set));
  return true;
}

}  // namespace mcla::gpu::denoiser_capture
