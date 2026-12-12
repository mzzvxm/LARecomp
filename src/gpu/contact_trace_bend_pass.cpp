#include "contact_trace_bend_pass.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "../../thirdparty/bend-sss/bend_sss_cpu.h"
#include "device.h"
#include "frame.h"
#include "host_precache.h"
#include "host_shaders.h"
#include "pass_timing.h"
#if defined(LARECOMP_GPU_HAS_VULKAN)
#include <plume_vulkan.h>
#endif

namespace mcla::gpu {
namespace {
constexpr uint32_t kVariantBase = 0x110;
constexpr uint64_t Key(unsigned variant) {
  return HostPrecache::Key(HostPrecache::kAmbientOcclusion, kVariantBase + variant);
}
constexpr const char* kNames[] = {"contact depth prepare", "contact bend 24", "contact bend 30", "contact bend 40",
                                  "contact bend 60", "contact bend 80", "contact bend 120", "contact bend resolve"};
bool HasWaveVote(Device& device) {
#if defined(LARECOMP_GPU_HAS_VULKAN)
  if (ActiveBackend() == Backend::kVulkan) {
    auto* gpu = static_cast<plume::VulkanDevice*>(device.device());
    if (!gpu || !gpu->physicalDevice || !vkGetPhysicalDeviceProperties2) return false;
    VkPhysicalDeviceSubgroupProperties subgroup{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties.pNext = &subgroup;
    vkGetPhysicalDeviceProperties2(gpu->physicalDevice, &properties);
    return (subgroup.supportedOperations & VK_SUBGROUP_FEATURE_VOTE_BIT) != 0;
  }
#endif
  return true;
}
struct PreparePush { float projection[4]; uint32_t size[2]; };
struct ShadowPush {
  float light[4];
  int offset[2];
  float inverse_size[2];
  float thickness, threshold, contrast;
  uint32_t options;
};
static_assert(sizeof(ShadowPush) == 48);
}  // namespace

bool ContactBendPass::Initialize(Device& device, FrameRing& frames, HostPasses& passes, bool listed_at_start) {
  device_ = &device;
  frames_ = &frames;
  passes_ = &passes;
  const auto wave = device.wave_ops();
  if ((wave.known && (!wave.basic || !wave.in_compute)) || !HasWaveVote(device)) return false;
  plume::RenderSamplerDesc sampler;
  sampler.minFilter = sampler.magFilter = plume::RenderFilter::NEAREST;
  sampler.mipmapMode = plume::RenderMipmapMode::NEAREST;
  sampler.addressU = sampler.addressV = sampler.addressW = plume::RenderTextureAddressMode::BORDER;
  sampler.borderColor = plume::RenderBorderColor::OPAQUE_BLACK;
  border_sampler_ = device.CreateSampler(sampler, "contact border sampler");
  if (!border_sampler_) return false;
  prepare_set_builder_.begin();
  prepare_set_builder_.addTexture(0);
  prepare_set_builder_.addReadWriteTexture(1);
  prepare_set_builder_.addReadWriteTexture(2);
  prepare_set_builder_.end();
  shadow_set_builder_.begin();
  shadow_set_builder_.addTexture(0);
  shadow_set_builder_.addSampler(1);
  shadow_set_builder_.addReadWriteTexture(2);
  shadow_set_builder_.end();
  const auto layout = [&](const plume::RenderDescriptorSetBuilder& set, unsigned push_size, const char* name) {
    plume::RenderPipelineLayoutBuilder builder;
    builder.begin(false, false);
    builder.addDescriptorSet(set);
    builder.addPushConstant(0, 1, push_size, plume::RenderShaderStageFlag::COMPUTE);
    builder.end();
    return device.CreatePipelineLayout(builder, name);
  };
  prepare_layout_ = layout(prepare_set_builder_, sizeof(PreparePush), "contact depth layout");
  shadow_layout_ = layout(shadow_set_builder_, sizeof(ShadowPush), "contact bend layout");
  if (!prepare_layout_ || !shadow_layout_) return false;
  const HostShaderBlob blobs[] = {MCLA_GPU_HOST_SHADER_BLOB(ao_bend_prepare_cs),
                                  MCLA_GPU_HOST_SHADER_BLOB(ao_bend_24_cs),
                                  MCLA_GPU_HOST_SHADER_BLOB(ao_bend_30_cs),
                                  MCLA_GPU_HOST_SHADER_BLOB(ao_bend_40_cs),
                                  MCLA_GPU_HOST_SHADER_BLOB(ao_bend_60_cs),
                                  MCLA_GPU_HOST_SHADER_BLOB(ao_bend_80_cs),
                                  MCLA_GPU_HOST_SHADER_BLOB(ao_bend_120_cs),
                                  MCLA_GPU_HOST_SHADER_BLOB(ao_bend_resolve_cs)};
  for (unsigned i = 0; i < shaders_.size(); ++i) {
    shaders_[i] = passes.CreateShader(blobs[i].data, blobs[i].size, blobs[i].name);
    if (!shaders_[i]) return false;
    if (listed_at_start) {
      listed_[i] = passes.precache().Add(Key(i), kNames[i], [this, i] {
        return device_->CreateComputePipeline({i == 0 ? prepare_layout_.get() : shadow_layout_.get(),
                                               shaders_[i].get(), i == 0 || i == 7 ? 8u : 64u,
                                               i == 0 || i == 7 ? 8u : 1u, 1}, kNames[i]);
      });
    }
  }
  return true;
}

plume::RenderPipeline* ContactBendPass::Pipeline(unsigned variant) {
  if (pipelines_[variant]) return pipelines_[variant].get();
  if (failed_[variant]) return nullptr;
  auto make = [this, variant] {
    return device_->CreateComputePipeline({variant == 0 ? prepare_layout_.get() : shadow_layout_.get(),
                                           shaders_[variant].get(), variant == 0 || variant == 7 ? 8u : 64u,
                                           variant == 0 || variant == 7 ? 8u : 1u, 1}, kNames[variant]);
  };
  auto& cache = passes_->precache();
  if (!listed_[variant]) {
    cache.AddLive("contact shadows", {{Key(variant), kNames[variant], make}});
    listed_[variant] = true;
  }
  if (!cache.Ready(Key(variant))) return nullptr;
  pipelines_[variant] = cache.Acquire(Key(variant), kNames[variant], make);
  failed_[variant] = !pipelines_[variant];
  return pipelines_[variant].get();
}

void ContactBendPass::RetireSets() {
  if (frames_ && prepare_set_) frames_->Retire(std::move(prepare_set_));
  if (frames_ && shadow_set_) frames_->Retire(std::move(shadow_set_));
  if (frames_ && resolve_set_) frames_->Retire(std::move(resolve_set_));
  prepare_set_.reset();
  shadow_set_.reset();
  resolve_set_.reset();
  linear_serial_ = 0;
}

bool ContactBendPass::Ensure(const HostImage& linear) {
  if (linear_serial_ != linear.serial || depth_.width != linear.width || depth_.height != linear.height) RetireSets();
  constexpr auto flags = plume::RenderTextureFlag::STORAGE | plume::RenderTextureFlag::UNORDERED_ACCESS;
  if (!passes_->EnsureImage(depth_, linear.width, linear.height, plume::RenderFormat::R32_FLOAT, "contact stored depth", flags) ||
      !passes_->EnsureImage(atomic_shadow_, linear.width, linear.height, plume::RenderFormat::R32_UINT, "contact atomic mask", flags) ||
      !passes_->EnsureImage(shadow_, linear.width, linear.height, plume::RenderFormat::R32_FLOAT, "contact bend mask", flags)) return false;
  if (!prepare_set_) {
    prepare_set_ = device_->CreateDescriptorSet(prepare_set_builder_, 3, 0, "contact depth set");
    shadow_set_ = device_->CreateDescriptorSet(shadow_set_builder_, 2, 1, "contact bend set");
    resolve_set_ = device_->CreateDescriptorSet(shadow_set_builder_, 2, 1, "contact resolve set");
    if (!prepare_set_ || !shadow_set_ || !resolve_set_) { RetireSets(); return false; }
    prepare_set_->setTexture(0, linear.texture.get(), plume::RenderTextureLayout::SHADER_READ, linear.view.get());
    prepare_set_->setTexture(1, depth_.texture.get(), plume::RenderTextureLayout::GENERAL, depth_.view.get());
    prepare_set_->setTexture(2, atomic_shadow_.texture.get(), plume::RenderTextureLayout::GENERAL, atomic_shadow_.view.get());
    shadow_set_->setTexture(0, depth_.texture.get(), plume::RenderTextureLayout::SHADER_READ, depth_.view.get());
    shadow_set_->setSampler(1, border_sampler_.get());
    shadow_set_->setTexture(2, atomic_shadow_.texture.get(), plume::RenderTextureLayout::GENERAL, atomic_shadow_.view.get());
    resolve_set_->setTexture(0, atomic_shadow_.texture.get(), plume::RenderTextureLayout::SHADER_READ, atomic_shadow_.view.get());
    resolve_set_->setSampler(1, border_sampler_.get());
    resolve_set_->setTexture(2, shadow_.texture.get(), plume::RenderTextureLayout::GENERAL, shadow_.view.get());
    linear_serial_ = linear.serial;
  }
  return true;
}

const HostImage* ContactBendPass::Record(plume::RenderCommandList* list, PassTiming& timing,
                                         const HostImage& linear, const float projection[4],
                                         const std::array<float, 4>& light, unsigned samples, contact_bend::Tuning tuning) {
  if (!device_ || !list || !linear.texture || !linear.width || !linear.height) return nullptr;
  const unsigned variant = samples <= 24 ? 1 : samples <= 30 ? 2 : samples <= 40 ? 3 :
                           samples <= 60 ? 4 : samples <= 80 ? 5 : 6;
  auto* prepare = Pipeline(0);
  auto* bend = Pipeline(variant);
  auto* resolve = Pipeline(7);
  if (!prepare || !bend || !resolve || !Ensure(linear)) return nullptr;
  using Layout = plume::RenderTextureLayout;
  namespace Stage = plume::RenderBarrierStage;
  const plume::RenderTextureBarrier prepare_barriers[] = {{linear.texture.get(), Layout::SHADER_READ},
                                                         {depth_.texture.get(), Layout::GENERAL},
                                                         {atomic_shadow_.texture.get(), Layout::GENERAL}};
  list->barriers(Stage::COMPUTE, prepare_barriers, 3);
  timing.Mark(list, "ao contact bend prepare");
  list->setComputePipelineLayout(prepare_layout_.get());
  list->setComputeDescriptorSet(prepare_set_.get(), 0);
  list->setPipeline(prepare);
  PreparePush args{};
  std::copy(projection, projection + 4, args.projection);
  args.size[0] = linear.width; args.size[1] = linear.height;
  list->setComputePushConstants(0, &args, 0, sizeof(args));
  list->dispatch((linear.width + 7) / 8, (linear.height + 7) / 8, 1);
  const plume::RenderTextureBarrier bend_barriers[] = {{depth_.texture.get(), Layout::SHADER_READ},
                                                      {atomic_shadow_.texture.get(), Layout::GENERAL}};
  list->barriers(Stage::COMPUTE, bend_barriers, 2);
  depth_.layout = Layout::SHADER_READ;
  atomic_shadow_.layout = Layout::GENERAL;
  timing.Mark(list, "ao contact bend");
  list->setComputePipelineLayout(shadow_layout_.get());
  list->setComputeDescriptorSet(shadow_set_.get(), 0);
  list->setPipeline(bend);
  int size[] = {int(linear.width), int(linear.height)}, min[] = {0, 0}, max[] = {size[0], size[1]};
  float projected[4];
  std::copy(light.begin(), light.end(), projected);
  const auto dispatch = Bend::BuildDispatchList(projected, size, min, max);
  ShadowPush push{};
  std::copy(std::begin(dispatch.LightCoordinate_Shader), std::end(dispatch.LightCoordinate_Shader), push.light);
  push.inverse_size[0] = 1.0f / linear.width; push.inverse_size[1] = 1.0f / linear.height;
  push.thickness = tuning.thickness; push.threshold = tuning.threshold; push.contrast = tuning.contrast;
  for (int i = 0; i < dispatch.DispatchCount; ++i) {
    const auto& d = dispatch.Dispatch[i];
    std::copy(std::begin(d.WaveOffset_Shader), std::end(d.WaveOffset_Shader), push.offset);
    push.options = tuning.options | (i == 0 ? 0x80000000u : 0u);
    list->setComputePushConstants(0, &push, 0, sizeof(push));
    list->dispatch(d.WaveCount[0], d.WaveCount[1], d.WaveCount[2]);
    // Split dispatches may write the same pixel. Complete one before the next
    // writes the shared visibility image.
    if (i + 1 < dispatch.DispatchCount) {
      list->barriers(Stage::COMPUTE, plume::RenderTextureBarrier(atomic_shadow_.texture.get(), Layout::GENERAL));
    }
  }
  const plume::RenderTextureBarrier resolve_barriers[] = {{atomic_shadow_.texture.get(), Layout::SHADER_READ},
                                                          {shadow_.texture.get(), Layout::GENERAL}};
  list->barriers(Stage::COMPUTE, resolve_barriers, 2);
  atomic_shadow_.layout = Layout::SHADER_READ;
  timing.Mark(list, "ao contact bend resolve");
  list->setComputeDescriptorSet(resolve_set_.get(), 0);
  list->setPipeline(resolve);
  list->dispatch((linear.width + 7) / 8, (linear.height + 7) / 8, 1);
  list->barriers(Stage::GRAPHICS, plume::RenderTextureBarrier(shadow_.texture.get(), Layout::SHADER_READ));
  shadow_.layout = Layout::SHADER_READ;
  return &shadow_;
}

void ContactBendPass::Release() {
  RetireSets();
  if (passes_) { passes_->ReleaseImage(depth_); passes_->ReleaseImage(atomic_shadow_); passes_->ReleaseImage(shadow_); }
}

void ContactBendPass::Shutdown() {
  Release();
  for (auto& pipeline : pipelines_) pipeline.reset();
  for (auto& shader : shaders_) shader.reset();
  prepare_layout_.reset(); shadow_layout_.reset(); border_sampler_.reset();
  device_ = nullptr; frames_ = nullptr; passes_ = nullptr;
}
}  // namespace mcla::gpu
