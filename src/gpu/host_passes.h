#pragma once
// ===========================================================================
// MCLA GPU renderer -- the renderer's own full-screen passes
// ===========================================================================
// The resolve conversions (resolve.h)
// and the present pass (present.h) draw one triangle over a viewport with a
// pixel shader that reads bindless textures by slot and takes its parameters
// from up to 64 bytes of push constants. One pipeline layout serves them all
// (hlsl/host_pass_common.hlsli): the BindlessHeap's texture set bound at
// spaces 0-3 -- Texture2D<float4>[], Texture2DMS<float4>[], Texture2D<uint4>[],
// Texture2DMS<uint4>[]: a descriptor carries its own dimension and format, so
// one set serves every view type, each declared in a space of its own as the
// guest shaders' layout does (layout.h) -- the BindlessHeap's sampler set at
// space 4 (FSR1's gathers, FXAA and SMAA filter; the other
// passes Load texels and leave it unused; hlsl/host_pass_samplers.hlsli) and
// the push range at (b0, space4).
//
// The pipelines the passes' owners can name at start are made ahead of their
// first use, off the render thread (host_precache.h); precache() is where they
// are listed and asked for.
//
// Threading: Initialize/Shutdown on the lifecycle thread; the rest on the
// render thread. CreatePipeline and CreateShader read only what Initialize
// made and call the Device's validated creation, so the host builder thread
// (host_precache.h) calls them too.
// ===========================================================================

#include <cstdint>
#include <memory>
#include <new>
#include <utility>

#include <plume_render_interface.h>

#include "host_precache.h"
#include "output_fallback.h"

namespace mcla::gpu {

class BindlessHeap;
class Device;
class EdramTargets;
class FrameRing;

// An image one host pass draws into and the next one samples: the texture, its view in a bindless slot, its framebuffer, and the
// layout it was left in (HostPasses::EnsureImage/DrawInto).
struct HostImage {
  // Release order matters: the view and the framebuffer read their texture when they are destroyed. The destructor (members in
  // reverse order: framebuffer, view, texture) is right; the defaulted move assignment assigned in declaration order and freed the
  // old texture BEFORE the old view (heap-use-after-free under ASan in GiField::Shutdown, Vulkan, 11-25). Move assignment therefore
  // destroys this image first, then move-constructs in place, so every field (also ones added later) moves and the order holds.
  HostImage() = default;
  HostImage(HostImage&&) noexcept = default;
  HostImage& operator=(HostImage&& other) noexcept {
    if (this != &other) {
      this->~HostImage();
      new (this) HostImage(std::move(other));
    }
    return *this;
  }
  ~HostImage() = default;

  std::unique_ptr<plume::RenderTexture> texture;
  std::unique_ptr<plume::RenderTextureView> view;
  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
  uint32_t slot = 0xFFFFFFFFu;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t samples = 1;  // 2, 4 or 8 for a multisampled colour target (EnsureImage), else 1
  // One number for each texture EnsureImage makes (never 0, never repeated in a session), kept when images trade places by a swap: whoever keeps an object that names TWO of them (a framebuffer of two
  // targets, ScreenShared's fused passes) tells it still stands by the serials, not by the texture's address, which a later texture can have.
  uint64_t serial = 0;
  uint64_t alias_bytes = 0;  // Same allocation size on both textures, counted once by the owner.
  plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
  plume::RenderTextureFlags flags = plume::RenderTextureFlag::RENDER_TARGET;
  plume::RenderTextureLayout layout = plume::RenderTextureLayout::UNKNOWN;
};

class HostPasses;

// A framebuffer that follows two HostImages across resize and retirement.
struct HostMrtPair {
  bool Ensure(HostPasses& passes, const HostImage& first, const HostImage& second,
              const char* name);
  void Release(HostPasses& passes);

  std::unique_ptr<plume::RenderFramebuffer> framebuffer;
  uint64_t first_serial = 0;
  uint64_t second_serial = 0;
};

class HostPasses {
  friend struct HostOutputImageFailureTest;
 public:
  // 32 bytes held every pass's constants until the HDR10 output (hdr.h) added the four values
  // its last passes take (48), and the present's and the DLSS frame generation's UI pass then
  // each took one more (the frame layers' gap, frame_layers.h Frame::gap); the passes that push
  // less push less.
  // Plume maps the range to 16 root constants on D3D12 and a 64-byte push range on Vulkan.
  // Several shaders use a smaller range than the common pipeline layout.
  //
  //
  static constexpr uint32_t kPushConstantBytes = 64;

  HostPasses() = default;
  ~HostPasses();
  HostPasses(const HostPasses&) = delete;
  HostPasses& operator=(const HostPasses&) = delete;

  bool Initialize(Device& device, FrameRing& frames, BindlessHeap& heap, EdramTargets& edram);
  // No pipeline made by CreatePipeline may still exist (the host builder
  // thread is stopped first, and the pipelines it made that nobody took die).
  void Shutdown();

  // The pipelines of the passes' owners made ahead of first use. Each owner
  // lists its own after its shaders exist (Initialize), the Renderer starts
  // the builder when all have, and each owner stops it first in its Shutdown:
  // the functions it was given name that owner's shaders.
  HostPrecache& precache() { return precache_; }

  // A pipeline drawing the full-screen triangle with `pixel_shader` into one
  // single-sampled target of `format`, written whole, no blending, no depth.
  // Null on failure (logged by Device).
  std::unique_ptr<plume::RenderPipeline> CreatePipeline(const plume::RenderShader& pixel_shader,
                                                        plume::RenderFormat format,
                                                        const char* name);
  // The same writing only the channels of `write_mask`
  // (plume::RenderColorWriteEnable bits): the scene's anti-aliasing keeps the
  // guest's alpha.
  std::unique_ptr<plume::RenderPipeline> CreatePipeline(const plume::RenderShader& pixel_shader,
                                                        plume::RenderFormat format,
                                                        uint8_t write_mask, const char* name);
  // The same with the target's blend as given (the UI layer split's put-back draws the scene
  // under the UI with INV_DEST_ALPHA / ONE, frame_layers.h).
  std::unique_ptr<plume::RenderPipeline> CreatePipeline(const plume::RenderShader& pixel_shader,
                                                        plume::RenderFormat format,
                                                        const plume::RenderBlendDesc& blend,
                                                        const char* name);
  // The same with another pipeline layout, for a pass with resources of its
  // own (resolve_memory.h's decode). The full-screen vertex shader reads none.
  std::unique_ptr<plume::RenderPipeline> CreatePipeline(const plume::RenderPipelineLayout& layout,
                                                        const plume::RenderShader& pixel_shader,
                                                        plume::RenderFormat format,
                                                        const char* name);

  // The same with another pipeline layout, the target's blend as given and its sample count (1, 2,
  // 4 or 8): for a pass drawing into a multisampled scene target (ao.h's apply pass, which
  // multiplies the colour of every sample by one factor).
  std::unique_ptr<plume::RenderPipeline> CreatePipeline(const plume::RenderPipelineLayout& layout,
                                                        const plume::RenderShader& pixel_shader,
                                                        plume::RenderFormat format,
                                                        const plume::RenderBlendDesc& blend,
                                                        uint32_t sample_count, const char* name);

  // The same for a pass drawing the full-screen triangle into SEVERAL single-sampled colour targets at
  // once (a multiple render target draw: `count` formats, 2 to 8, target i of the framebuffer has
  // formats[i]), each written whole, no blending, no depth: ssr.h's trace with its confidence target
  // The framebuffer is the caller's (Device::CreateFramebuffer with the same targets).
  std::unique_ptr<plume::RenderPipeline> CreatePipeline(const plume::RenderPipelineLayout& layout,
                                                        const plume::RenderShader& pixel_shader,
                                                        const plume::RenderFormat* formats,
                                                        uint32_t count, const char* name);
  // The same for a pass whose pixel shader writes `count` targets (SV_Target0 ... count - 1, at most 8) of the formats given: each written whole, no blending, one sample (the depth chain's
  // pass and the Hi-Z's level beside it). The layout is the caller's, as above.
  std::unique_ptr<plume::RenderPipeline> CreateMrtPipeline(const plume::RenderPipelineLayout& layout,
                                                           const plume::RenderShader& pixel_shader,
                                                           const plume::RenderFormat* formats,
                                                           uint32_t count, const char* name);
  // A framebuffer of `count` colour targets (no depth) for a pass made with CreateMrtPipeline, the textures of HostImages made with the default flags and one size. Null on failure (logged by Device).
  // Retired with RetireFramebuffer, after the lists that name it.
  std::unique_ptr<plume::RenderFramebuffer> CreateMrtFramebuffer(const plume::RenderTexture* const* colors,
                                                                 uint32_t count, const char* name);

  // The pass layout (bindless texture sets, samplers, push constants), for a pipeline made with the
  // overload that takes a layout and a sample count. After Initialize.
  const plume::RenderPipelineLayout& layout() const { return *layout_; }

  // Binds the layout, the four texture sets and the sampler set on `list`.
  void Bind(plume::RenderCommandList* list, const plume::RenderPipelineLayout* layout = nullptr) const;
  std::unique_ptr<plume::RenderPipelineLayout> CreateLayout(uint32_t push_bytes, const char* name,
                                                           bool vertex_input = false) const;

  // A shader from a host blob (host_shaders.h). Null on failure (logged).
  std::unique_ptr<plume::RenderShader> CreateShader(const void* data, uint64_t size,
                                                    const char* name);

  // `image` at `width` x `height` in `format`, a colour target with a 2D view
  // in a bindless slot: kept when it already is that, otherwise made anew (the
  // old one retired after the lists that name it). False when it cannot be
  // made (logged with `name`; the image is left empty). `flags` other than the
  // default make an image a compute pass writes (a temporal upscaler's output:
  // plume::RenderTextureFlag::STORAGE | UNORDERED_ACCESS): with no RENDER_TARGET
  // in them it has no framebuffer and DrawInto must not be used on it. `samples` above 1 (a render
  // target with the default flags only) makes it multisampled, for second draws that test a
  // multisampled depth (upscaler_masks.h): its slot is read as a Texture2DMS (host_pass_common.hlsli
  // space 1), and DrawInto must not be used on it either.
  bool EnsureImage(HostImage& image, uint32_t width, uint32_t height, plume::RenderFormat format,
                   const char* name,
                   plume::RenderTextureFlags flags = plume::RenderTextureFlag::RENDER_TARGET,
                   uint32_t samples = 1);
  // A scene or presentation image whose allocation failure must be remembered
  // against the active output, even when its own extent is the render size.
  bool EnsureOutputImage(output_fallback::Kind kind, HostImage& image, uint32_t width,
                         uint32_t height, plume::RenderFormat format, const char* name,
                         plume::RenderTextureFlags flags = plume::RenderTextureFlag::RENDER_TARGET,
                         uint32_t samples = 1);
  void RecordOutputFailure(output_fallback::Kind kind);
  // Its slot back to the heap and its objects to the FrameRing.
  void ReleaseImage(HostImage& image);

  // Allocates two colour targets at the same offset. An owner must activate each
  // before its first write and finish all reads before activating its partner.
  bool EnsureAliasedTargets(HostImage& first, const plume::RenderTextureDesc& first_desc,
                            const char* first_name, HostImage& second,
                            const plume::RenderTextureDesc& second_desc, const char* second_name);
  void ActivateAliasedTarget(plume::RenderCommandList* list, HostImage& image) const;
  // A framebuffer of `color` (the one colour target) with `depth` attached beside it, which a pass over
  // a game's draws draws with (upscaler_masks.h): the depth is not written when the pipeline says not.
  // Null on failure (logged by Device). Retired with RetireFramebuffer, after the lists that name it.
  std::unique_ptr<plume::RenderFramebuffer> CreateFramebuffer(const plume::RenderTexture* color,
                                                              const plume::RenderTexture* depth,
                                                              const char* name);
  void RetireFramebuffer(std::unique_ptr<plume::RenderFramebuffer> framebuffer);
  // Outside a render pass: the full-screen triangle into all of `image` with
  // `pipeline` and `push` (cleared to zero first when `clear`, and on the
  // image's first use: a new render target is initialised before it is drawn
  // into, D3D12 debug layer id 1422), leaving no framebuffer bound and `image`
  // readable by the next pass.
  void DrawInto(plume::RenderCommandList* list, HostImage& image,
                const plume::RenderPipeline* pipeline, const void* push, uint32_t push_size,
                bool clear = false, const plume::RenderPipelineLayout* layout = nullptr) const;
  // Like DrawInto, with both images at the same extent and attached in this order.
  void DrawMrtPair(plume::RenderCommandList& list, const plume::RenderFramebuffer& framebuffer,
                   HostImage& first, HostImage& second, const plume::RenderPipeline& pipeline,
                   const void* push, uint32_t push_size,
                   const plume::RenderPipelineLayout* layout = nullptr) const;
  // `count` more draws of the full-screen triangle into an image that already holds a pass's result (never cleared here), one render pass, each with the scissor
  // rects[i] and the push block pushes + i * push_size: a pass that writes only some texels of a rectangle (its pixel shader discards the rest) and leaves the others as they were.
  // Leaves the image readable like DrawInto. No call for count 0.
  void DrawRectsInto(plume::RenderCommandList* list, HostImage& image,
                     const plume::RenderPipeline* pipeline, const plume::RenderRect* rects,
                     const void* pushes, uint32_t push_size, uint32_t count) const;

 private:
  bool FinishImage(HostImage& image, const plume::RenderTextureDesc& desc, const char* name);
  uint64_t next_alias_attempt_ = 0;
  Device* device_ = nullptr;
  EdramTargets* output_targets_ = nullptr;
  FrameRing* frames_ = nullptr;
  BindlessHeap* heap_ = nullptr;
  std::unique_ptr<plume::RenderPipelineLayout> layout_;
  std::unique_ptr<plume::RenderShader> vertex_shader_;
  HostPrecache precache_;
  uint32_t image_failures_logged_ = 0;
  uint64_t image_serial_ = 0;
};

}  // namespace mcla::gpu
