// MCLA GPU renderer -- the replay of the guest's frames. See scene.h.

#include "scene.h"
#include "depth_offset_rules.h"
#include "compat_switches_settings.h"
#include "denoiser_reference_request.h"
#include "denoiser_setting.h"
#include "car_body_decal_link.h"

#include <algorithm>
#include <cassert>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <string_view>

#if defined(_WIN32)
#include <intrin.h>
#elif !defined(__APPLE__) || !defined(__aarch64__)
#include <x86intrin.h>
#endif

#include "settings/larecomp_settings.h"
#include <rex/xenos/texture.h>
#include <rex/logging/log_category.h>

#include "backend.h"
#include "ab.h"
#include "ao.h"
#include "car_dump.h"
#include "traffic_shadow.h"
#include "car_frame.h"
#include "hdr_tonemap_rules.h"
#include "headlight_rig.h"
#include "light_manager.h"
#include "gi_apply.h"
#include "vpl.h"
#include "gi_bounce_settings.h"
#include "capture_readback.h"
#include "mc_engine/keyboard_native.h"
#include "mc_engine/cinematic/capture_mode.h"
#include "gi_integration.h"
#include "local_lights.h"
#include "rt_world_frame.h"
#include "local_shadow.h"
#include "mirror_glass.h"
#include "car_rt_scene.h"
#include "car_selfrefl.h"
#include "car_shadow_map.h"
#include "mirror_overlay.h"
#include "vehicle_fx_pass.h"
#include "../mc_engine/hooks/vinyl_trace.h"
#include "mirror_view.h"
#include "cut_request.h"
#include "gfx_preset_apply.h"

#include <utility>
#include "aniso_rules.h"
#include "cpu_timing.h"
#include "cycles.h"
#include "descriptors.h"
#include "draw_decode.h"
#include "draw_state.h"
#include "env_hold_link.h"
#include "format.h"
#include "gbuffer.h"
#include "screen_shared.h"
#include "ssr.h"
#include "gpu.h"
#include "layout.h"
#include "mc_engine/display/ultrawide.h"
#include "native_gfx/vertex_declaration.h"
#include "occlusion.h"
#include "pass_timing.h"
#include "cascade_schedule.h"
#include "post.h"
#include "resolve.h"
#include "clouds.h"
#include "resolve_memory.h"
#include "samplers.h"
#include "scene_noise.h"
#include "view_context.h"
#include "shafts.h"
#include "shaderpack/variant_chain.h"
#include "shaderpack/variants/car_selfrefl.h"
#include "spec_occlusion_rules.h"
#include "side_views.h"
#include "volumetrics.h"
#include "sync_builds.h"
#include "temporal.h"
#include "texture_names.h"
#include "textures.h"
#include "title_puddle_capture.h"
#include "thread_load.h"
#include "upscaler_math.h"
#include "variant_wait.h"
#include "watch.h"
#include "mc_engine/input/adaptive_triggers.h"




namespace mcla::gpu {

namespace nfx = mcla::native_gfx;

namespace {

using Clock = std::chrono::steady_clock;

// Root CBVs need 256-byte placement (D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_
// ALIGNMENT); the SPIR-V shaders' float4 loads need 16. One rule for both.
constexpr uint64_t kConstantAlignment = 256;

const char* SkipName(uint32_t skip) {
  static const char* const kNames[] = {
      "device lost",
      "VS unreadable",
      "PS unreadable",
      "declaration unreadable or too long",
      "index buffer unreadable",
      "inline vertices unreadable",
      "inline vertices unterminated",
      "primitive type not drawable",
      "VS not in the pack",
      "PS not in the pack",
      "shader stage mismatch",
      "target format without a host format",
      "input layout cannot be supplied",
      "EDRAM mode",
      "colour target gap",
      "pipeline not created",
      "pipeline pending (being made in the background)",
      "constant upload failed",
      "geometry",
      "EDRAM target not made",
      "framebuffer not made",
  };
  return skip < std::size(kNames) ? kNames[skip] : "?";
}

const char* DrawKindName(DrawKind kind) {
  switch (kind) {
    case DrawKind::kIndexed: return "indexed";
    case DrawKind::kAuto: return "auto";
    case DrawKind::kInline: return "inline";
  }
  return "?";
}

// EDRAM ownership. A blend whose result does not depend on what
// the target held: the destination factor ZERO in both parts, no MIN/MAX
// (they ignore the factors), no source factor that reads the destination.
bool BlendIgnoresDestination(const xreg::RB_BLENDCONTROL& b) {
  const auto reads = [](xe::BlendFactor f) {
    return f == xe::BlendFactor::kDstColor || f == xe::BlendFactor::kOneMinusDstColor ||
           f == xe::BlendFactor::kDstAlpha || f == xe::BlendFactor::kOneMinusDstAlpha ||
           f == xe::BlendFactor::kSrcAlphaSaturate;
  };
  const auto min_max = [](xe::BlendOp op) {
    return op == xe::BlendOp::kMin || op == xe::BlendOp::kMax;
  };
  return b.color_destblend == xe::BlendFactor::kZero &&
         b.alpha_destblend == xe::BlendFactor::kZero && !min_max(b.color_comb_fcn) &&
         !min_max(b.alpha_comb_fcn) && !reads(b.color_srcblend) && !reads(b.alpha_srcblend);
}

// Whether a draw can be taken to write every sample inside its scissor: one
// rectangle (the census's full-target rect, 24.3) or a quad of two triangles,
// every sample of PA_SC_AA_MASK, and nothing that can reject a sample -- a
// kill in the pixel shader, alpha test, alpha to mask, a depth or stencil
// test. Whether it really spans its scissor is for its coverage check
// (EdramTargets).
bool TakeCandidate(const XenosState& s, const DrawRecord& r, uint32_t samples) {
  bool shape = false;
  switch (xe::PrimitiveType(r.primitive)) {
    case xe::PrimitiveType::kRectangleList:
      shape = r.count == 3;
      break;
    case xe::PrimitiveType::kTriangleList:
      shape = r.count == 6;
      break;
    case xe::PrimitiveType::kTriangleStrip:
    case xe::PrimitiveType::kTriangleFan:
    case xe::PrimitiveType::kQuadList:
      shape = r.count == 4;
      break;
    default:
      break;
  }
  if (!shape || (r.flags & kDrawPsKills)) {
    return false;
  }
  if ((s.color_control.alpha_test_enable &&
       s.color_control.alpha_func != xe::CompareFunction::kAlways) ||
      s.color_control.alpha_to_mask_enable) {
    return false;
  }
  const uint32_t all_samples = (1u << samples) - 1;
  if ((s.aa_mask & all_samples) != all_samples) {
    return false;
  }
  if (s.depth_bound) {
    const xreg::RB_DEPTHCONTROL& dc = s.depth_control;
    if (dc.z_enable && dc.zfunc != xe::CompareFunction::kAlways) {
      return false;
    }
    if (dc.stencil_enable &&
        (dc.stencilfunc != xe::CompareFunction::kAlways ||
         (dc.backface_enable && dc.stencilfunc_bf != xe::CompareFunction::kAlways))) {
      return false;
    }
  }
  return true;
}

// Whether a draw writes the stencil at all, and whether it writes all of it
// with a value that does not depend on what it held: ALWAYS, REPLACE when it
// passes (with no failing depth test, TakeCandidate), all 8 bits, both faces.
bool StencilWrites(const XenosState& s) {
  const xreg::RB_DEPTHCONTROL& dc = s.depth_control;
  const auto face = [](xe::StencilOp fail, xe::StencilOp zfail, xe::StencilOp zpass,
                       uint32_t write_mask) {
    return (write_mask & 0xFFu) != 0 &&
           (fail != xe::StencilOp::kKeep || zfail != xe::StencilOp::kKeep ||
            zpass != xe::StencilOp::kKeep);
  };
  return face(dc.stencilfail, dc.stencilzfail, dc.stencilzpass, s.stencil.stencilwritemask) ||
         (dc.backface_enable && face(dc.stencilfail_bf, dc.stencilzfail_bf, dc.stencilzpass_bf,
                                     s.stencil_bf.stencilwritemask));
}

bool StencilReplacesAll(const XenosState& s) {
  const xreg::RB_DEPTHCONTROL& dc = s.depth_control;
  const auto face = [](xe::CompareFunction func, xe::StencilOp zpass, uint32_t write_mask) {
    return func == xe::CompareFunction::kAlways && zpass == xe::StencilOp::kReplace &&
           (write_mask & 0xFFu) == 0xFFu;
  };
  return face(dc.stencilfunc, dc.stencilzpass, s.stencil.stencilwritemask) &&
         (!dc.backface_enable ||
          face(dc.stencilfunc_bf, dc.stencilzpass_bf, s.stencil_bf.stencilwritemask));
}

// The recording state a draw would set equals what the list holds.
bool SameViewport(const plume::RenderViewport& a, const plume::RenderViewport& b) {
  return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height &&
         a.minDepth == b.minDepth && a.maxDepth == b.maxDepth;
}

bool SameRect(const plume::RenderRect& a, const plume::RenderRect& b) {
  return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

bool SameBuffer(const plume::RenderBufferReference& a, const plume::RenderBufferReference& b) {
  return a.ref == b.ref && a.offset == b.offset;
}

bool SameIndexBuffer(const plume::RenderIndexBufferView& a, const plume::RenderIndexBufferView& b) {
  return SameBuffer(a.buffer, b.buffer) && a.size == b.size && a.format == b.format;
}

bool SameVertexBuffers(uint32_t bound_count, const plume::RenderVertexBufferView* bound_views,
                       const plume::RenderInputSlot* bound_slots, const DrawGeometry& g,
                       const plume::RenderInputSlot* slots) {
  if (bound_count != g.slot_count) {
    return false;
  }
  for (uint32_t i = 0; i < g.slot_count; ++i) {
    if (!SameBuffer(bound_views[i].buffer, g.vertex_views[i].buffer) ||
        bound_views[i].size != g.vertex_views[i].size || bound_slots[i].index != slots[i].index ||
        bound_slots[i].stride != slots[i].stride ||
        bound_slots[i].classification != slots[i].classification) {
      return false;
    }
  }
  return true;
}

const char* ConversionName(uint32_t conversion) {
  static const char* const kNames[] = {"none",       "quad list", "quad strip", "fan/polygon",
                                       "rect list",  "line loop", "unsupported"};
  return conversion < std::size(kNames) ? kNames[conversion] : "?";
}

// The pass a draw opens, for PassTiming: the targets' pitch and
// samples, then each colour target and the depth one as format@base.
std::string PassLabel(EdramTargets::Target* const* colors, uint32_t count,
                      const EdramTargets::Target* depth) {
  const EdramKey& first = count ? colors[0]->key : depth->key;
  std::string label = std::format("{} {}x", first.pitch, first.samples);
  for (uint32_t i = 0; i < count; ++i) {
    const char* name = format::ColorTargetFormat(colors[i]->key.format).guest_name;
    label += std::format(" {}@{}", name, colors[i]->key.base_tiles);
  }
  if (depth) {
    const char* name = format::DepthTargetFormat(depth->key.format).guest_name;
    label += std::format(" / {}@{}", name, depth->key.base_tiles);
  }
  return label;
}

// A colour target for the composite census: its key and scale in
// one word.
uint64_t CompositeTarget(const EdramTargets::Target* target) {
  if (!target) {
    return CompositeCensus::kNoTarget;
  }
  const EdramKey& k = target->key;
  return CompositeCensus::Pack(k.base_tiles, k.pitch, k.depth, k.format, k.samples,
                               target->scale.n);
}

// mcla_gpu_census_scale: a fetch of a resolve product made at another
// scale than the draw's, logged once per product, scales and filters (the
// first 64): how the reads across scales sample.
void NoteScaleRead(std::unordered_set<uint64_t>& logged, const TextureFetch& fetch,
                   const uint32_t dwords[6], const TextureCache::Binding& bound, Scale scale) {
  xe::TextureFetch f;
  std::memcpy(&f, dwords, sizeof(f));
  const auto filter = [](xe::TextureFilter v) {
    switch (v) {
      case xe::TextureFilter::kPoint: return "point";
      case xe::TextureFilter::kLinear: return "linear";
      case xe::TextureFilter::kBaseMap: return "base map";
      default: return "from the fetch";
    }
  };
  const uint64_t id = uint64_t(fetch.key.base_page) ^ uint64_t(fetch.key.format) << 32 ^
                      uint64_t(bound.product_scale.n & 0x7Fu) << 38 ^ uint64_t(scale.n & 0x7Fu) << 45 ^
                      uint64_t(uint32_t(f.mag_filter) & 3u) << 52 ^
                      uint64_t(uint32_t(f.min_filter) & 3u) << 54 ^
                      uint64_t(uint32_t(f.mip_filter) & 3u) << 56 ^
                      uint64_t(uint32_t(f.aniso_filter) & 7u) << 58;
  if (logged.size() < 64 && logged.insert(id).second) {
    REXLOG_INFO("[gpu] census scale: {} ({}x, {}) read by a draw at {}x {}; mag {}, min {}, mip "
                "{}, aniso {}",
                fetch.key.Describe(), bound.product_scale,
                bound.depth_source ? "a depth source" : "colour", scale,
                bound.scale == bound.product_scale ? "directly"
                : bound.product_scale > scale      ? "through a reduced copy"
                                                   : "through an enlarged copy",
                filter(f.mag_filter), filter(f.min_filter), filter(f.mip_filter),
                uint32_t(f.aniso_filter));
  }
}

// The squeeze of a UI draw (Scene::UiSqueezeOf): its position's x becomes centre + (x - centre) * k
// on the screen, and then `shift` of the screen's width further (Scene::UiShiftOf: a HUD piece
// that hud_width moves toward an edge; 0 for the rest of the UI). The draw's NDC is
// x_ndc = oPos.x * scale + offset * w; the same map on NDC is k * x_ndc + (1 - k) * u + 2 * shift *
// screen / viewport, u being where the screen's centre is in the draw's own NDC (the draw's host
// viewport need not be the whole screen). mc::frame::SqueezeCentreNdc / SqueezeMoveNdc / SqueezeNdc are
// that arithmetic, checked by frame_fit_test.cpp.
// CHECK: that the epilogue's NDC is linear in the viewport's pixels as ComputeViewport makes it, for
// the screen-space draws with clipping disabled too (the squeeze is checked on the HUD only).
void SqueezeSharedX(SharedConstants& shared, const plume::RenderViewport& viewport,
                    uint32_t screen_width, float k, float shift) {
  if (!(viewport.width > 0.0f)) {
    return;
  }
  const float u = mc::frame::SqueezeCentreNdc(float(screen_width), viewport.x, viewport.width, false);
  const float move = mc::frame::SqueezeMoveNdc(shift, float(screen_width), viewport.width, false);
  shared.pos_scale[0] *= k;
  shared.pos_offset[0] = mc::frame::SqueezeNdc(shared.pos_offset[0], k, u, move);
}

// The same along y, for a TALL picture: the draw's y is squeezed about the middle of the screen's height by k
// and moved `shift` of the screen's height further, downwards when positive. ComputeViewport negates y (the
// guest's pixels grow downwards, Direct3D's NDC upwards), so the centre and the move take the other sign
// (the `flipped` of the helpers).
void SqueezeSharedY(SharedConstants& shared, const plume::RenderViewport& viewport,
                    uint32_t screen_height, float k, float shift) {
  if (!(viewport.height > 0.0f)) {
    return;
  }
  const float u = mc::frame::SqueezeCentreNdc(float(screen_height), viewport.y, viewport.height, true);
  const float move = mc::frame::SqueezeMoveNdc(shift, float(screen_height), viewport.height, true);
  shared.pos_scale[1] *= k;
  shared.pos_offset[1] = mc::frame::SqueezeNdc(shared.pos_offset[1], k, u, move);
}

// The same map on the scissor, outwards to whole pixels: what the guest clips its UI to stays where
// the squeezed (and moved) UI is.
plume::RenderRect SqueezeScissorX(const plume::RenderRect& rect, uint32_t screen_width, float k,
                                  float shift) {
  const double centre = 0.5 * double(screen_width);
  const double move = double(shift) * double(screen_width);
  const int32_t width = int32_t(screen_width);
  plume::RenderRect out = rect;
  out.left =
      std::clamp(int32_t(std::floor(centre + (double(rect.left) - centre) * k + move)), 0, width);
  out.right =
      std::clamp(int32_t(std::ceil(centre + (double(rect.right) - centre) * k + move)), 0, width);
  return out;
}

// The same along y (a tall picture): the rows of the scissor, outwards to whole pixels.
plume::RenderRect SqueezeScissorY(const plume::RenderRect& rect, uint32_t screen_height, float k,
                                  float shift) {
  const double centre = 0.5 * double(screen_height);
  const double move = double(shift) * double(screen_height);
  const int32_t height = int32_t(screen_height);
  plume::RenderRect out = rect;
  out.top =
      std::clamp(int32_t(std::floor(centre + (double(rect.top) - centre) * k + move)), 0, height);
  out.bottom =
      std::clamp(int32_t(std::ceil(centre + (double(rect.bottom) - centre) * k + move)), 0, height);
  return out;
}

// Whether an inline draw of one rectangle -- three vertices of a rectangle list, or four to six of a
// quad or two triangles -- covers the whole screen: what a fade, a tint or a dimmed backdrop is. The
// positions are the first stream's POSITION as the guest wrote them, before the vertex shader: for
// the rectangle list the game draws its full-screen passes with, in guest pixels or in the clip
// space (-1..1) of a pass-through shader; for the others in guest pixels only (a unit quad that a
// matrix scales to a panel has the other spaces' numbers too).
// CHECK: that the game's fades are inline draws with positions in pixels (or a rectangle list), the
// log line of Scene::UiSqueezeOf says which kind it found; one drawn from a vertex buffer is not
// looked at and stays squeezed.
bool InlineRectCoversScreen(const DrawView& view, const InputLayout& layout, bool rect_list,
                            uint32_t screen_width, uint32_t screen_height, const char** space) {
  const DrawRecord& r = view.record();
  if (r.kind != DrawKind::kInline || layout.streams.empty() || r.inline_stride == 0 ||
      r.count < 3 || r.count > 6 || r.inline_bytes < r.count * r.inline_stride) {
    return false;
  }
  const int32_t offset = layout.streams[0].position_offset;
  if (offset < 0 || uint32_t(offset) + 8 > r.inline_stride) {
    return false;
  }
  float x[7], y[7];
  uint32_t n = r.count;
  const uint8_t* data = view.inline_data();
  for (uint32_t v = 0; v < n; ++v) {
    const uint8_t* at = data + size_t(v) * r.inline_stride + uint32_t(offset);
    const uint32_t bx = LoadBe32(at);
    const uint32_t by = LoadBe32(at + 4);
    std::memcpy(&x[v], &bx, 4);
    std::memcpy(&y[v], &by, 4);
  }
  if (rect_list && n == 3) {
    // The fourth corner of a rectangle list is made from the first three.
    x[3] = x[0] + x[2] - x[1];
    y[3] = y[0] + y[2] - y[1];
    n = 4;
  }
  float lo_x = x[0], hi_x = x[0], lo_y = y[0], hi_y = y[0];
  for (uint32_t v = 0; v < n; ++v) {
    if (!std::isfinite(x[v]) || !std::isfinite(y[v])) {
      return false;
    }
    lo_x = std::min(lo_x, x[v]);
    hi_x = std::max(hi_x, x[v]);
    lo_y = std::min(lo_y, y[v]);
    hi_y = std::max(hi_y, y[v]);
  }
  const float w = float(screen_width), h = float(screen_height);
  if (lo_x <= 0.5f && hi_x >= w - 0.5f && lo_y <= 0.5f && hi_y >= h - 0.5f) {
    *space = "pixels";
    return true;
  }
  if (rect_list && lo_x <= -0.999f && hi_x >= 0.999f && lo_y <= -0.999f && hi_y >= 0.999f) {
    *space = "clip";
    return true;
  }
  return false;
}

}  // namespace

float Scene::UiSqueezeOf(const DrawView& view, const XenosState& state, const PipelineKey& key,
                         const InputLayout* layout, PrimitiveConversion conversion, float* clip) {
  *clip = 1.0f;
  ui_phone_draw_ = false;
  ui_hide_draw_ = false;
  // The picture's shape (mc_engine/display/ultrawide.h): a wide one squeezes the UI sideways, a tall one vertically.
  ui_vertical_ = mc::ultrawide::Tall();
  if (!ui_phase_) {
    return 1.0f;
  }
  // The Sidekick phone and the pause menu's card, at any aspect ratio (the phone's draws: see the 3D models
  // below). While the pause menu is open the game parks the phone just past the screen's left edge, with a
  // sliver of it still in the picture (on a television that is the overscan; on a monitor it shows, at 16:9
  // at the screen's edge): the card is drawn first in such a frame, and the phone's draws after it are not
  // drawn. The phone drawn in a frame without the card (free roam) is drawn.
  //
  //
  constexpr uint64_t kPauseCardVs = 0xC5D4645CF8A34EDCull;   // the card's 828-index frame
  constexpr uint64_t kPhoneMeshVs = 0x6137CE3EB560D293ull;   // the phone's two meshes
  constexpr uint64_t kPhoneScreenVs = 0xEFE38E9E73C08B45ull; // the phone's screen quad, after its meshes
  bool phone = false;
  if (view.record().kind != DrawKind::kInline) {
    const uint64_t vs = view.record().vs_identity;
    const bool phone_mesh = vs == kPhoneMeshVs;
    phone = phone_mesh || (ui_after_phone_mesh_ && vs == kPhoneScreenVs);
    ui_after_phone_mesh_ = phone_mesh;
    if (vs == kPauseCardVs) {
      ui_card_this_frame_ = true;
    }
    if (phone && ui_card_this_frame_) {
      ui_hide_draw_ = true;
      return 1.0f;
    }
  }
  // The world icons: the game's own 3D view put them where their points are on the widened picture,
  // and their depth test needs the position unmoved (mc_engine/display/ultrawide.h).
  // CHECK: the icons of a race (racers, checkpoints, places) are drawn inside the bracket the hooks
  // make (ultrawide.cpp, Patch_UiWorldIcons_*); one drawn outside it is squeezed with the HUD.
  if (ui_world_) {
    return 1.0f;
  }
  const double fraction = ui_vertical_ ? mc::ultrawide::UiHeightFraction() : mc::ultrawide::UiWidthFraction();
  if (!(fraction < 0.999)) {
    return 1.0f;
  }
  // The screen's own image (colour or its stencil masks): the width of the game's screen.
  uint32_t screen_width = 0, screen_height = 0;
  if (!edram_->GuestScreen(&screen_width, &screen_height, /*quiet=*/true) ||
      state.surface_pitch != screen_width) {
    return 1.0f;
  }
  ui_screen_height_ = screen_height;
  if (key.color_count != 0) {
    const ColorTargetState& color = state.color[0];
    if (!color.bound || (color.format != xe::ColorRenderTargetFormat::k_8_8_8_8 &&
                         color.format != xe::ColorRenderTargetFormat::k_8_8_8_8_GAMMA)) {
      return 1.0f;
    }
    // CHECK: that what the UI phase draws with blending off is only copies of the scene (the pause
    // view's first draw, the tone map) and full-screen backgrounds, which must keep the whole
    // screen; a UI element drawn with blending off would stay stretched.
    const plume::RenderBlendDesc blend = UnpackBlend(key.blend[0]);
    if (!blend.blendEnabled || blend.renderTargetWriteMask == 0) {
      return 1.0f;
    }
    // A fade, a tint or a dimmed backdrop (a blended rectangle over the whole screen) is stretched
    // with the picture, not squeezed with the HUD: squeezed, it would leave the sides unfaded.
    const char* space = "";
    if (layout &&
        InlineRectCoversScreen(view, *layout, conversion == PrimitiveConversion::kRectList,
                               screen_width, screen_height, &space)) {
      if (ultrawide_fills_logged_ < 12) {
        ++ultrawide_fills_logged_;
        const DrawRecord& r = view.record();
        REXLOG_INFO("[gpu] ultrawide: a full-screen UI draw is stretched, not squeezed ({}: VS {:016X} "
                    "PS {:016X}, {} vertices, positions in {}) ({} of 12 logged)",
                    conversion == PrimitiveConversion::kRectList ? "rectangle list" : "quad or triangles",
                    r.vs_identity, r.ps_identity, r.count, space, ultrawide_fills_logged_);
      }
      return 1.0f;
    }
  } else if (!state.depth_bound) {
    return 1.0f;
  }
  // The game's 3D objects among the UI (the pause menu's card, the Sidekick phone, the menus' globe) are
  // drawn from vertex buffers, with a camera the hooks widened like every other: on the wide picture they
  // already have their 16:9 shape and place, and squeezed they came out narrower by the same factor and
  // nearer the middle. What the UI draws flat (the Flash player's shapes, text and bitmaps, the fades) are
  // inline draws (a census at 3440x1440, 2026-11-12: every squeezed draw of the HUD and the menus was
  // inline; the card's two meshes and the phone's were indexed).
  // The UI's own models (they write depth: the card, the phone) are still clipped to the middle 16:9
  // like the rest of the UI, so that what the game puts beyond a 16:9 screen's edge stays out of sight
  // (the phone, parked at the left edge while the pause menu is open, shows the sliver a 16:9 screen
  // shows). What the world draws after the scene is composed (the airplanes in the sky: depth tested,
  // not written) is not clipped: it belongs to the whole wide picture.
  //
  //
  // (In a tall picture every "middle 16:9" of this function is the middle band of the screen's height, the
  // squeeze and the clip are along y, and the phone is a bottom piece.)
  // The Sidekick phone is a left piece of the HUD: hud_width moves it toward the screen's left edge as it
  // moves the minimap, whose corner it pops up over at 16:9 (the sliver of it the game
  // leaves in the picture while paused is not drawn at all, above). Its draws, in the order a
  // frame makes them (3440x1440, 2026-11-12): two meshes with the vertex shader kPhoneMeshVs (1587 and 306
  // indices), then its screen, a quad with kPhoneScreenVs, the pause menu's card's shader too (the card is
  // an 828-index frame, kPhoneScreenVs' 96-index contents follow it, and it stays where it is): so a draw
  // with kPhoneScreenVs is the phone's only right after the phone's meshes.
  // The phone's draw sequence keeps its screen and body together.
  //
  //
  *clip = float(fraction);
  if (view.record().kind != DrawKind::kInline) {
    if (!state.depth_control.z_write_enable) {
      *clip = 1.0f;
    }
    const DrawRecord& r = view.record();
    ui_phone_draw_ = phone;
    if (ultrawide_3d_logged_ < ultrawide_3d_vs_.size() &&
        std::find(ultrawide_3d_vs_.begin(), ultrawide_3d_vs_.begin() + ultrawide_3d_logged_,
                  r.vs_identity) == ultrawide_3d_vs_.begin() + ultrawide_3d_logged_) {
      ultrawide_3d_vs_[ultrawide_3d_logged_++] = r.vs_identity;
      REXLOG_INFO("[gpu] ultrawide: a UI draw from a vertex buffer keeps its shape (a 3D object: VS {:016X} "
                  "PS {:016X}, {} {}, {}) ({} of 12 shaders logged)",
                  r.vs_identity, r.ps_identity, r.count,
                  r.kind == DrawKind::kIndexed ? "indices" : "vertices",
                  *clip < 1.0f ? "clipped to the middle 16:9" : "not clipped",
                  ultrawide_3d_logged_);
    }
    return 1.0f;
  }
  ui_after_phone_mesh_ = false;
  return float(fraction);
}

void Scene::OnUiMessage(uint32_t bucket) {
  switch (bucket) {
    case mc::ultrawide::kUiWorldBegin:
      ui_world_ = true;
      break;
    case mc::ultrawide::kUiWorldEnd:
      ui_world_ = false;
      break;
    case mc::ultrawide::kUiPieceLeft:
      ui_piece_side_ = -1;
      ui_piece_at_edge_ = false;
      break;
    case mc::ultrawide::kUiPieceRight:
      ui_piece_side_ = 1;
      ui_piece_at_edge_ = false;
      break;
    case mc::ultrawide::kUiEdgeLeft:
      ui_piece_side_ = -1;
      ui_piece_at_edge_ = true;
      break;
    case mc::ultrawide::kUiEdgeRight:
      ui_piece_side_ = 1;
      ui_piece_at_edge_ = true;
      break;
    case mc::ultrawide::kUiPieceTop:
      ui_piece_vert_ = -1;
      ui_piece_at_edge_ = false;
      break;
    case mc::ultrawide::kUiPieceBottom:
      ui_piece_vert_ = 1;
      ui_piece_at_edge_ = false;
      break;
    case mc::ultrawide::kUiEdgeBottom:
      ui_piece_vert_ = 1;
      ui_piece_at_edge_ = true;
      break;
    case mc::ultrawide::kUiPieceEnd:
      ui_piece_side_ = 0;
      ui_piece_vert_ = 0;
      ui_piece_at_edge_ = false;
      break;
    default:
      break;
  }
}

float Scene::UiShiftOf(float squeeze) {
  if (ui_phone_draw_) {
    // The Sidekick phone (UiSqueezeOf): a left piece of the HUD, moved by hud_width as the minimap is (at
    // 16:9 it pops up over the minimap's corner; in a tall picture the minimap is a bottom piece and so is it).
    ui_phone_draw_ = false;
    const float t_phone = float(mc::ultrawide::HudWidthFraction());
    if (!(squeeze < 1.0f)) {
      return 0.0f;
    }
    return (ui_vertical_ ? t_phone : -t_phone) * (1.0f - squeeze) * 0.5f;
  }
  // CHECK: that every draw of a HUD piece is one UiSqueezeOf squeezes (blended, into the screen's image,
  // or a depth-only mask): one it leaves whole stays where the guest drew it and the piece tears.
  const int side = ui_vertical_ ? ui_piece_vert_ : ui_piece_side_;
  if (side == 0 || !(squeeze < 1.0f)) {
    return 0.0f;
  }
  // t is 0 while the picture is 16:9, which UiSqueezeOf has already seen as a squeeze of 1.
  // A clip that always sits at its edge (kUiEdgeLeft / kUiEdgeRight / kUiEdgeBottom) moves as a piece does at
  // t = 1.
  const float t = ui_piece_at_edge_ ? 1.0f : float(mc::ultrawide::HudWidthFraction());
  return float(side) * t * (1.0f - squeeze) * 0.5f;
}

void Scene::Initialize(UploadRing& upload, Pipelines& pipelines, Samplers& samplers,
                       GeometryCache& geometry, EdramTargets& edram, TextureCache& textures,
                       ResolveCache& resolve, const GuestLayout& layout,
                       const BindlessHeap& heap, PassTiming& pass_timing, PostAa& post) {
  pass_timing_ = &pass_timing;
  post_ = &post;
  upload_ = &upload;
  pipelines_ = &pipelines;
  samplers_ = &samplers;
  geometry_ = &geometry;
  edram_ = &edram;
  draw_target_memo_ = {};
  msaa_.Initialize(edram, pipelines);
  textures_ = &textures;
  resolve_ = &resolve;
  layout_ = &layout;
  heap_ = &heap;
  base_shared_ = SharedConstants{};
  tone_switch_ = {};
  for (uint32_t i = 0; i < kFetchSlotCount; ++i) {
    base_shared_.texture_2d[i] = kNullTexture2DSlot;
    base_shared_.texture_3d[i] = kNullTexture3DSlot;
    base_shared_.texture_cube[i] = kNullTextureCubeSlot;
    base_shared_.sampler[i] = kSamplerLinearWrap;
  }
  // Host targets at the guest's size for now: the pixel position in guest
  // pixels is the host's (contract v7, set per target).
  base_shared_.inv_resolution_scale[0] = 1.0f;
  base_shared_.inv_resolution_scale[1] = 1.0f;
  // The vector bank swap against the scalar one, once.
  VerifySwapBankToHost();
  cycles::Measure();  // the base of the first window's TSC rate
  ab::Initialize();
  profile_ = larecomp::settings::mcla_gpu_scene_profile.Get();
  census_scale_ = larecomp::settings::mcla_gpu_census_scale.Get();
  geometry_->SetProfile(profile_);
  render_cpu_mask_ = larecomp::settings::render_cpu_mask.Get();
  draw_timing_requested_ = larecomp::settings::mcla_gpu_draw_timing.Get();
  mirror_census_ = larecomp::settings::mcla_gpu_mirror_census.Get();
  ApplyRenderCpu();
  draw_census_.Configure();
  target_census_.Configure();
}

void Scene::ReleaseToneCapture() {
  tone_capture_valid_ = false;
  if (capture_passes_) {
    capture_passes_->ReleaseImage(tone_capture_target_);
    capture_passes_->ReleaseImage(tone_capture_input_);
    capture_passes_->ReleaseImage(tone_capture_output_);
  }
  capture_passes_ = nullptr;
}

void Scene::ApplyRenderCpu() {
  // Each saving also follows ab::B() (ab.h): with mcla_gpu_ab_interleave on, the statistics windows alternate it, so one run
  // measures both; off, B() is always true and the mask alone decides.
  const bool candidate = ab::B();
  const bool sampled = candidate && render_cpu::Has(render_cpu_mask_, render_cpu::kSampledDrawTimers);
  const bool timed = render_cpu::DrawTimingWanted(draw_timing_requested_, profile_, ab::Enabled(), mirror_census_);
  draw_sampler_.Configure(sampled, timed);
  geometry_->SetDrawTiming(sampled, timed);
  device_cache_ = candidate && render_cpu::Has(render_cpu_mask_, render_cpu::kDeviceCache);
  banks_.SetDeviceCache(device_cache_);
}

void Scene::LapStart() {
  if (profile_) {
    lap_ =
#if defined(__APPLE__) && defined(__aarch64__)
        cycles::Now();
#else
        __rdtsc();
#endif
  }
}

void Scene::Lap(Stage stage) {
  if (profile_) {
    const uint64_t now =
#if defined(__APPLE__) && defined(__aarch64__)
        cycles::Now();
#else
        __rdtsc();
#endif
    stage_cycles_[size_t(stage)] += now - lap_;
    lap_ = now;
  }
}

void Scene::ReportProfile(const char* why, double frames, const ThreadLoad::Sample& load) {
  if (!profile_) {
    return;
  }
  static const char* const kNames[] = {"banks",     "decode",   "shaders", "geometry",
                                       "pipeline",  "constants", "textures", "upload",
                                       "targets",   "bind pipeline", "bind constants",
                                       "bind state", "bind streams", "draw"};
  static_assert(std::size(kNames) == size_t(Stage::kCount));
  std::string text;
  double sum = 0.0;
  for (size_t i = 0; i < stage_cycles_.size(); ++i) {
    const double ms = cycles::ToNs(stage_cycles_[i]) / frames / 1e6;
    sum += ms;
    text += std::format("{}{} {:.3f}", text.empty() ? "" : ", ", kNames[i], ms);
  }
  static const char* const kMemoNames[] = {"targets", "pipeline", "vs", "ps", "state", "target sig"};
  static_assert(std::size(kMemoNames) == size_t(Memo::kCount));
  std::string memos;
  for (size_t i = 0; i < memo_hits_.size(); ++i) {
    memos += std::format("{}{} {:.1f}%", memos.empty() ? "" : ", ", kMemoNames[i],
                         memo_tries_[i] ? 100.0 * double(memo_hits_[i]) / double(memo_tries_[i]) : 0.0);
  }
  const InputLayouts::MemoStats layouts = input_layouts_.TakeMemoStats();
  memos += std::format(", layout {:.1f}%",
                       layouts.first.tries ? 100.0 * double(layouts.first.hits) / double(layouts.first.tries) : 0.0);
  const auto append_memo = [&](const char* name, DrawMemoStats stats) {
    memos += std::format(", {} {}/{}", name, stats.hits, stats.tries);
  };
  append_memo("layout 2way", layouts.second);
  if (pipelines_) {
    const auto stats = pipelines_->TakeDrawMemoProfile();
    append_memo("pipeline key 2way", stats.build_key);
    append_memo("pipeline get 2way", stats.get);
  }
  //
  REXLOG_INFO("[gpu] scene ({}): profile ms/frame: {} | sum {:.3f} | memo hits: {}", why, text,
              sum, memos);
  // The render thread's CPU by record type, and its loop (the rest).
  if (load.total_cycles) {
    std::string records;
    uint64_t record_sum = 0;
    for (uint32_t i = 0; i < uint32_t(RecordType::kCount); ++i) {
      record_sum += load.record_cycles[i];
      if (load.record_cycles[i]) {
        records += std::format("{}{} {:.3f}", records.empty() ? "" : ", ",
                               RecordTypeName(RecordType(i)),
                               cycles::ToNs(load.record_cycles[i]) / frames / 1e6);
      }
    }
    const uint64_t busy =
        load.total_cycles - std::min(load.total_cycles, load.idle_cycles + load.gpu_wait_cycles);
    REXLOG_INFO("[gpu] scene ({}): thread cpu ms/frame by record: {} | loop {:.3f}", why, records,
                cycles::ToNs(busy - std::min(busy, record_sum)) / frames / 1e6);
  }
  stage_cycles_.fill(0);
  memo_hits_.fill(0);
  memo_tries_.fill(0);
}

void Scene::ResetListState() {
  bound_ = ListState{};
}

void Scene::BeginFrame(plume::RenderCommandList* list, uint32_t slot) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kFrameBegin);
  view_context::BeginFrame(larecomp::settings::mcla_gpu_online_view_legacy.Get());
  cutout_test_ = compat::ParseCutoutTest(larecomp::settings::mcla_gpu_cutout_test.Get());
  cutout_leave_out_ = compat::ParseCutoutLeaveOut(larecomp::settings::mcla_gpu_cutout_leave_out.Get());
  cutout_late_depth_ = compat::FixesCutouts(compat::ParseCutoutFix(larecomp::settings::mcla_gpu_cutout_late_depth.Get()),
                                            compat::g_d3d12_intel_arc, compat::g_d3d12_intel_arc);
  cutout_magenta_ = larecomp::settings::mcla_gpu_cutout_magenta.Get();
  cutout_counts_ = {};
  cutout_passes_ = {};
  main_colour_clears_ = 0;
  cutout_depth_owed_ = false;
  cutout_clear_due_ = false;
  cutout_depth_clear_ = {};
  cutout_depth_clears_ = 0;
  const auto context = view_context::Current();
  if (view_context_tracker_.Observe(scene_noise::Get().presents.load(std::memory_order_relaxed),
                                    view_context::HasStamp(), context)) {
    REXLOG_INFO("[gpu] view context: 4 guest samples classify as {}; stamp {}, session {}, menu {}, garage {}, legacy {}",
                view_context::IsPause(4, context) ? "pause world" : "game view",
                view_context::HasStamp(), context.session, view_context::MenuName(context.menu), context.garage, context.legacy);
  }
  list_ = list;
  slot_ = slot;
  const bool target_sig = larecomp::settings::mcla_gpu_target_sig.Get();
  if (target_sig != target_sig_) {
    state_memo_.draw_scale_valid = false;
    target_sig_ = target_sig;
  }
  layout_two_way_ = larecomp::settings::mcla_gpu_layout_two_way.Get();
  const bool raw_fetch_keys = larecomp::settings::mcla_gpu_fetch_memo_raw.Get();
  batch_constant_banks_ = larecomp::settings::mcla_gpu_batch_constant_banks.Get();
  if (pipelines_) {
    pipelines_->SetDrawMemo(layout_two_way_);
  }
  scale_depth_bias_ = larecomp::settings::mcla_gpu_scale_depth_bias.Get() && larecomp::settings::mcla_gpu_work_17oct.Get();
  gate_unused_rt_scene_ = larecomp::settings::mcla_gpu_gate_unused_rt_scene.Get();
  skip_identity_bloom_ = larecomp::settings::mcla_gpu_skip_identity_bloom.Get();
  mirror_class_ = larecomp::settings::mcla_gpu_mirror_class.Get();
  mirror_rect_ = (mirror_class_ || mirror_census_) ? mirror_draws::Current() : mirror_draws::Rect{};
  geometry_->BeginFrame(slot);
  draw_sampler_.NextFrame();  // the statistic's timed draws move on by one each frame (render_cpu.h)
  edram_->BeginFrame(list, slot);
  if (mirror_view_) {
    mirror_view_->BeginFrame();
  }
  if (mirror_overlay_) {
    mirror_overlay_->BeginFrame();  // reads mcla_gpu_mirror_overlay and the assumed distance; the census line (mirror_overlay.h)
  }
  textures_->BeginFrame(slot);
  resolve_->BeginFrame(slot);
  if (samplers_->FrameSettingChanged() || raw_fetch_keys != fetch_memo_raw_) {
    // A cached binding used the old anisotropy or the old fetch-key encoding.
    fetch_memo_raw_ = raw_fetch_keys;
    fetch_memo_.fill(FetchMemo{});
    last_fetch_.fill(nullptr);
  }
  const uint64_t preset_generation = gfx_preset::Generation();
  if (preset_generation != preset_generation_) {
    preset_generation_ = preset_generation;
    rendered_preset_ = gfx_preset::Current();
    preset_cut_ = true;
    if (screen_) screen_->ResetPresetHistory();
    if (ao_) ao_->ResetPresetHistory();
    if (car_refl_) car_refl_->ResetPresetHistory();
    if (ssr_) ssr_->ResetPresetHistory();
    if (local_lights_) local_lights_->ResetPresetHistory();
    if (shafts_) shafts_->ResetPresetHistory();
    if (vol_) vol_->ResetPresetHistory();
    if (clouds_) clouds_->ResetHistory();
    if (gi_integration_) gi_integration_->NoteRequestedCut();
  }
  if (frame_serial_ == 0) rendered_preset_ = gfx_preset::Current();
  ++frame_serial_;
  tone_capture_valid_ = false;
  tone_capture_stamp_ = {};
  tone_capture_constants_ = {};
  if (title_puddle_capture_) title_puddle_capture_->BeginFrame(frame_serial_);
  sample_env_light_ = false;
  anchor_cut_ = false;
  visual_mask_ = mc::cinematic::CaptureVisualMask();
  visual_hdr_rows_ = 0;
  const bool capture_class = (visual_mask_ & vis::Bit(vis::kClass)) != 0;
  const bool capture_reflhit = (visual_mask_ & vis::Bit(vis::kReflHit)) != 0;
  const bool capture_roadrefl = (visual_mask_ & vis::Bit(vis::kRoadRefl)) != 0;
  if (rt_world_) {
    rt_world_->BeginFrame(frame_serial_);  // Discard the previous frame's world inputs (rt_world_frame.h).
  }
  //
  //
  const bool garage_lighting = view_context::UseStampedMenu() ? view_context::Current().garage : menu_world::GarageLighting();
  const bool pause_world_fx = larecomp::settings::mcla_gpu_pause_world_fx.Get();
  const bool garage_fx = larecomp::settings::mcla_gpu_garage_fx.Get();
  const bool menu_atmosphere = larecomp::settings::mcla_gpu_atmosphere_menu_views.Get();
  const auto menu = view_context::UseStampedMenu() ? view_context::Current().menu : larecomp::keyboard::CurrentMenuState();
  const auto pause_fx_candidate = gbuffer::PauseFxViewOf(pause_world_fx, menu, garage_lighting, garage_fx);
  headlight_rig::SampleRoute(local_lights_ != nullptr && local_lights_->SampleRtLights());  // Sample the live route once so the light pass and the rig use the same value this frame.
  if (local_lights_) {
    local_lights_->BeginFrame(pause_fx_candidate);  // reads its settings and makes its wants of the G-buffer, the shared products and the light manager, which read them at their own BeginFrame
  }
  if (ssr_) {
    // The screen-space reflections' setting and their wants of the shared products and the G-buffer (ssr.h, ssr_rules.h WantedPlanes / WantedProducts: only while the row is on), BEFORE the G-buffer and the
    // screen owner read their wants just below: the effect's planes, Hi-Z and capture are there in this very frame (frame_order.h kBeginSsr, lag 0: it stood after the owners and lagged a frame).
    ssr_->SetCaptureHitWanted(capture_reflhit || capture_roadrefl);
    ssr_->SetCaptureRoadWanted(capture_roadrefl);
    ssr_->BeginFrame(pause_fx_candidate);
  }
  if (gi_integration_) {
    gi_integration_->BeginFrame(frame_serial_);  // the probe field's frame starts (its setting, its Inputs): BEFORE the apply below, which reads whether the field runs to make its wants (gi_integration.h)
  }
  if (gi_apply_) {
    gi_apply_->BeginFrame();  // the probe field's apply: its wants (RT1 and RT2, the depth chain) only while the field runs, and the frame's latch of the screen-space bounce light's share
  }
  if (gbuffer_) {
    const auto consumer = gbuffer::Consumer::kVisualCapture;
    gbuffer_->Want(consumer, capture_class || capture_reflhit ? gbuffer::ConsumerPlanes(consumer) : 0);
    if (!capture_class) gbuffer_->ReleaseCaptureClass();
    if (!capture_reflhit) gbuffer_->ReleaseCaptureReflectionFallback();
  }
  watch::BeginFrame(frame_serial_);
  scene_noise::SetCountHeld(larecomp::settings::mcla_gpu_noise_held.Get());  // a held scene's noise keeps counting (scene_noise.h NoiseIndex)
  if (scene_noise::BeginFrame()) {
    REXLOG_INFO("[gpu] scene noise: the first guest frame of a scene carries update {} (renderer frame {}): the noise follows the scene's updates from here", scene_noise::CurrentUpdate(), frame_serial_);
  }
  const uint64_t targets_before = edram_->change_serial();
  if (temporal_) {
    temporal_->RequestCaptureVectors(capture_class || (visual_mask_ & vis::Bit(vis::kMotion)));
    // A frame boundary: nothing is recorded in `list` yet, so the temporal system may change the
    // scene's scale (and the path) here.
    temporal_->BeginFrame(slot, list);
    temporal_->masks().BeginFrame();  // no draw is recorded again into a coverage image yet
  }
  // The host MSAA level (msaa_level.h): the same boundary, after the path's own change, which may
  // have remade the targets this frame. It is 1 while an upscaler runs and changes once the path has
  // settled (without a temporal system, always).
  msaa_.BeginFrame(list, temporal_ && temporal_->UpscalerNext(),
                   !temporal_ || temporal_->PathSettled(),
                   edram_->change_serial() != targets_before);
  if (car_refl_) {
    // CHECK: switching the car reflection source off withdraws its colour capture
    // this frame, while another consumer can still keep it.
    car_refl_->BeginFrame(pause_fx_candidate);
  }
  if (vpl_) vpl_->BeginFrame(frame_serial_);
  if (screen_) {
    screen_->BeginFrame(frame_serial_);  // the shared screen products: reads the consumers' wants and the debug view, before the AO declares its own (screen_shared.h)
  }
  if (ao_) {
    ao_->BeginFrame(gbuffer_ ? pause_fx_candidate : gbuffer::PauseFxView::kNone);
  }
  if (gbuffer_) {
    // CHECK: live AO and RR switches publish and withdraw planes at this boundary on both APIs.
    gbuffer_->BeginFrame(frame_serial_, pause_fx_candidate);
  }
  const auto pause_fx = gbuffer_ && gbuffer_->tracks_pause_fx() ? pause_fx_candidate : gbuffer::PauseFxView::kNone;
  const auto atmosphere_view = gbuffer::PauseFxViewOf(menu_atmosphere, menu, garage_lighting, menu_atmosphere);
  if (shafts_) {
    shafts_->BeginFrame(atmosphere_view, (visual_mask_ & vis::Bit(vis::kShafts)) != 0);
  }
  if (clouds_) {
    clouds_->BeginFrame();
  }
  if (vol_) {
    vol_->BeginFrame(atmosphere_view, (visual_mask_ & vis::Bit(vis::kVol)) != 0);
  }
  if (mirror_glass_) {
    mirror_glass_->BeginFrame();  // the side mirrors' glass finder (mirror_glass.h): reads its setting and asks CarFrame for the next frame's draws; BEFORE CarFrame::BeginFrame, which starts a requested frame
  }
  if (vehicle_fx_ && vehicle_fx_->BeginFrame() && car_frame_) {
    car_frame_->Request();  // a car's light effects are placed by this frame's own draws (vehicle_fx_pass.h); BEFORE CarFrame::BeginFrame
  }
  if (car_frame_) {
    car_frame_->BeginFrame();
  }
  if (headlights_) {
    headlights_->BeginFrame();
  }
  if (car_shadow_) {
    car_shadow_->BeginFrame();
  }
  if (light_manager_) {
    light_manager_->BeginLights(frame_serial_, slot);  // the frame's lights (light_manager.h): before the replay, which picks its cars from them when mcla_gpu_light_frame says so (LU-4c)
  }
  if (local_shadow_) {
    local_shadow_->BeginFrame(pause_fx, gbuffer_ && gbuffer_->has_pause_fx_camera());
  }
  if (light_manager_) {
    light_manager_->BeginFrame(frame_serial_, slot);  // the last trigger's maps (passive unless mcla_gpu_lights_census or mcla_gpu_light_frame is set); after the rig's and the replay's own
  }
  ResetListState();
  marked_framebuffer_ = nullptr;
  if (layers_) {
    layers_->Request(FrameLayers::kRequesterVisualCapture, capture_class);
    layers_->BeginFrame();
  }
  if (hdr_tone_) {
    hdr_tone_->BeginFrame();
  }
  // Uploads of the previous frame live in another slot's memory.
  ForgetDeviceUploads();
  last_shared_span_ = UploadSpan{};
  variant_uploads_.ForgetSpans();
  draws_since_flush_ = 0;
}

void Scene::EndFrame(plume::RenderCommandList* list) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kFrameEnd);
  // The render pass closes before the geometry's copies and the present pass.
  if (list && bound_.framebuffer) {
    list->setFramebuffer(nullptr);
  }
  if (layers_) {
    // A frame that ended with the UI layer started puts its target back first.
    layers_->EndFrame(list);
  }
  // The colour encodes of the frame into the resolve memory, as one batch.
  pass_timing_->Mark(list, "resolve memory encode (batch)");
  resolve_->memory().Flush(list, ResolveMemory::FlushReason::kEndOfFrame);
  pass_timing_->Mark(list, "end-of-frame copies");
  marked_framebuffer_ = nullptr;
  geometry_->EndFrame(list);
  ResetListState();
  list_ = nullptr;
  ForgetDeviceUploads();
  last_shared_span_ = UploadSpan{};
  variant_uploads_.ForgetSpans();
  draws_since_flush_ = 0;
}

void Scene::BeforeFlush(plume::RenderCommandList* list) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kEndOfList);
  if (list && bound_.framebuffer) {
    list->setFramebuffer(nullptr);
  }
}

void Scene::OnListChanged(plume::RenderCommandList* list) {
  // The upload memory belongs to the slot, not to the list: what was uploaded
  // stays valid for the rest of the frame. Bindings belong to the list.
  list_ = list;
  draws_since_flush_ = 0;
  ResetListState();
  marked_framebuffer_ = nullptr;
}

void Scene::BindFramebuffer(plume::RenderCommandList* list,
                            plume::RenderFramebuffer* framebuffer) {
  if (bound_.framebuffer == framebuffer) {
    return;
  }
  list->setFramebuffer(framebuffer);
  bound_.framebuffer = framebuffer;
}

void Scene::UiLayersBeforeDraw(FrameLayers::DrawAction action, plume::RenderCommandList* list) {
  if (bound_.framebuffer) {
    list->setFramebuffer(nullptr);
    bound_.framebuffer = nullptr;
  }
  if (action == FrameLayers::DrawAction::kStart) {
    layers_->Start(list);
  } else {
    layers_->End(list);
  }
  // It bound its own layout, pipeline, viewport and scissor, and drew into the UI target.
  ResetListState();
  marked_framebuffer_ = nullptr;
}

void Scene::PrepareHdrDraw(PreparedDraw& d, const PipelineInputs& inputs,
                           const ConstantBanks::Banks& banks, uint32_t host_samples) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kHdrDuplicate);
  HdrToneMap::DrawFacts facts;
  facts.vs = d.vs;
  facts.ps = d.ps;
  facts.key = &d.key;
  facts.color0 = ColorEdramKey(d.state, 0);
  facts.host_samples = host_samples;
  facts.scale = d.scale;
  facts.state = &d.state;
  facts.viewport = &d.viewport.viewport;
  facts.ps_bank = banks.ps;
  // FXAA and SMAA do not run at the marker while an upscaler is on (OnComposite): not a reason to
  // keep the float scene off. CHECK: HDR on + FSR + mcla_gpu_aa=fxaa gives the float scene.
  facts.aa_held_off = temporal_ && temporal_->HoldsAaOff(false);
  const HdrToneMap::Action action = hdr_tone_->Classify(facts);
  if (action == HdrToneMap::Action::kNone) {
    return;
  }
  PipelineKey variant;
  hdr_tone_->VariantKey(action, d.key, &variant);
  // A pipeline nobody made yet is built in the background: the second draw (and with it the frame's
  // float scene) waits for it, the game's own draw does not. While a capture runs (sync_builds.h)
  // nothing waits: the lookup makes or waits for the pipeline.
  const Deferral deferral{&Scene::AlwaysMaySkip, nullptr, sync_builds::Kind::kHdrVariant};
  bool pending = false;
  plume::RenderPipeline* pipeline = pipelines_->Get(variant, inputs, &deferral, &pending);
  if (!pipeline) {
    hdr_tone_->Failed(action, HdrToneMap::Cause::kPipeline, pending,
                      HdrToneMap::AddsLight(d.key.blend[0]));
    return;
  }
  d.hdr_action = action;
  d.hdr_pipeline = pipeline;
}

void Scene::PrepareToneCapture(PreparedDraw& d, const PipelineInputs& inputs,
                               const ConstantBanks::Banks& banks, const SharedConstants& shared,
                               const PipelineKey& drawn_key, size_t tone_view) {
  namespace sp = larecomp::shaderpack;
  namespace chain = sp::chain;
  namespace tone = hdr_tonemap_rules;
  if (!larecomp::settings::mcla_capture_tone_curve.Get()) return;
  const auto stamp = vis::CurrentFrameStamp(vis::Bit(vis::kToneCurve));
  if (!vis::ToneCaptureRequested(true, stamp)) return;
  tone_capture_valid_ = false;
  if (!capture_passes_ || !d.ps || !d.vs || tone_view >= tone_switch_.size() ||
      !tone::AcceptsToneMapWord(drawn_key.ps_variant) || drawn_key.color_count != 1 ||
      drawn_key.sample_count != 1 || HdrToneMap::DepthCanReject(drawn_key) ||
      UnpackBlend(drawn_key.blend[0]).blendEnabled) return;
  const auto* hdr_variant = shaders_.FindHdrVariant(d.ps->key);
  if (!hdr_variant || !hdr_variant->DrawnWith(d.vs->key)) return;
  const auto& viewport = d.viewport.viewport;
  if (viewport.x != 0.0f || viewport.y != 0.0f || !(viewport.width > 0.0f) ||
      !(viewport.height > 0.0f) || viewport.width > 16384.0f || viewport.height > 16384.0f) return;
  tone::ToneDrawParameters parameters{};
  double grey = 0.0;
  if (!tone::ToneDrawParametersFromBank(d.ps->tone_registers, banks.ps, &parameters) ||
      !tone::GameCurveMidGrey(parameters.white_squared, &grey, parameters.brightness)) return;
  const bool selected = chain::HasFeature(drawn_key.ps_variant, sp::kFeatureToneCurve);
  const bool hdr = d.hdr_action == HdrToneMap::Action::kToneMap && d.hdr_shared;
  const uint32_t word = variant_wait::ToneCaptureWord(true, true, drawn_key.ps_variant, hdr);
  const uint32_t features = chain::FeaturesOf(word);
  if (!d.ps->HasWord(word)) return;
  PipelineKey key;
  HdrToneMap::VariantKey(HdrToneMap::Action::kAfter, drawn_key, &key);
  key.ps_variant = word;
  const Deferral deferral{&Scene::AlwaysMaySkip, nullptr, sync_builds::Kind::kHdrVariant};
  bool pending = false;
  auto* pipeline = pipelines_->Get(key, inputs, &deferral, &pending);
  if (!pipeline) return;
  const auto layout = chain::LayoutConstants(features);
  std::array<UploadSpan, 2> spans{};
  for (uint32_t i = 0; i < spans.size(); ++i) {
    spans[i] = upload_->Allocate(slot_, layout.total_bytes, kConstantAlignment);
    if (!spans[i]) return;
    std::memcpy(spans[i].cpu, &shared, sizeof(shared));
    if (hdr) std::memcpy(spans[i].cpu + chain::OffsetOf(features, sp::kFeatureHdrScene),
                         &hdr_tone_->constants(), sizeof(HdrSceneConstants));
    if (selected) {
      const auto& constants = hdr ? d.hdr_tone_constants : d.tone_constants;
      std::memcpy(spans[i].cpu + chain::OffsetOf(features, sp::kFeatureToneCurve), &constants, sizeof(constants));
    }
    const float mode[4] = {float(i + 1), 0.0f, 0.0f, 0.0f};
    std::memcpy(spans[i].cpu + chain::OffsetOf(features, sp::kFeatureToneCapture), mode, sizeof(mode));
  }
  const auto& hdr_constants = hdr ? hdr_tone_->constants() : HdrSceneConstants{};
  const auto& chosen = hdr ? d.hdr_tone_constants : d.tone_constants;
  if (++tone_capture_serial_ == 0) ++tone_capture_serial_;
  d.tone_capture_constants = {tone_capture_serial_, selected ? uint32_t(chosen.choice) : 0u,
      selected ? tone_switch_[tone_view].grey : float(grey), hdr ? hdr_constants.peak : 1.0f,
      hdr ? hdr_tone_->paper_white() : 100.0f, parameters.white_squared, parameters.brightness,
      hdr, hdr ? hdr_constants.knee : 0.0f, hdr ? hdr_constants.highlights : 0.0f};
  d.tone_capture_stamp = stamp;
  d.tone_capture_width = uint32_t(viewport.width);
  d.tone_capture_height = uint32_t(viewport.height);
  d.tone_capture_shared = spans;
  d.tone_capture_pipeline = pipeline;
}

bool Scene::RecordHdrDuplicate(const PreparedDraw& d, plume::RenderCommandList* list) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kHdrDuplicate);
  HostImage* image = hdr_tone_->Image(d.hdr_action);
  if (!image) {
    return false;  // the frame has no float scene (the tone map's image failure is logged by Image)
  }
  pass_timing_->Mark(list, "hdr scene");
  // The layout change and a new image's first clear happen outside the game's render pass.
  const bool first_use = image->layout == plume::RenderTextureLayout::UNKNOWN;
  if (image->layout != plume::RenderTextureLayout::COLOR_WRITE) {
    list->setFramebuffer(nullptr);
    list->barriers(plume::RenderBarrierStage::GRAPHICS,
                   plume::RenderTextureBarrier(image->texture.get(),
                                               plume::RenderTextureLayout::COLOR_WRITE));
    image->layout = plume::RenderTextureLayout::COLOR_WRITE;
  }
  list->setFramebuffer(image->framebuffer.get());
  if (first_use) {
    // A new colour target is initialised before it is drawn into, as the EDRAM targets and
    // HostPasses::DrawInto do (D3D12 debug layer id 1422).
    list->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 0.0f));
  } else if (d.hdr_action == HdrToneMap::Action::kToneMap) {
    // The image is drawn again every frame and the tone map's quad leaves its first host column and
    // row out at a render scale (Scale::HalfPixelGap: the D3D pixel centre starts it half a guest
    // pixel in). A light drawn again after it adds to what is there, so without this the border
    // adds up from frame to frame and keeps an earlier view's. Cleared with each new float scene it
    // holds at most one frame's light; the consumers read it from the next column and row anyway
    // (FrameLayers::Frame::gap), so this only spares one that does not a huge value.
    // CHECK: clearColor with two rectangles on this image's framebuffer on D3D12 (debug layer) and
    // Vulkan (validation), the same call EdramTargets::ClearColor makes with one.
    const uint32_t gap = d.scale.HalfPixelGap();
    if (gap != 0) {
      const plume::RenderRect strips[2] = {
          plume::RenderRect(0, 0, int32_t(gap), int32_t(image->height)),
          plume::RenderRect(0, 0, int32_t(image->width), int32_t(gap))};
      list->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 0.0f), strips, 2);
    }
  }
  // Everything the game's draw bound, set again: the list's own state is not trusted across the
  // framebuffer switch, and the list state is forgotten afterwards (ResetListState below).
  list->setGraphicsPipelineLayout(layout_->layout());
  list->setGraphicsDescriptorSet(heap_->texture_set(), 0);
  list->setGraphicsDescriptorSet(heap_->texture_set(), 1);
  list->setGraphicsDescriptorSet(heap_->texture_set(), 2);
  list->setGraphicsDescriptorSet(heap_->sampler_set(), 3);
  list->setPipeline(d.hdr_pipeline);
  const UploadSpan& shared = d.hdr_shared ? d.hdr_shared : d.shared_constants;
  if (ActiveBackend() == Backend::kD3D12) {
    list->setGraphicsRootDescriptor(d.vs_constants.reference(), GuestLayout::kVertexConstants);
    list->setGraphicsRootDescriptor(d.ps_constants.reference(), GuestLayout::kPixelConstants);
    list->setGraphicsRootDescriptor(shared.reference(), GuestLayout::kSharedConstants);
  } else {
    const uint64_t addresses[3] = {d.vs_constants.device_address, d.ps_constants.device_address,
                                   shared.device_address};
    list->setGraphicsPushConstants(0, addresses, 0, sizeof(addresses));
  }
  list->setViewports(&d.viewport.viewport, 1);
  list->setScissors(&d.scissor, 1);
  if (pipelines_->dynamic_depth_bias()) {
    list->setDepthBias(0.0f, 0.0f, 0.0f);  // no depth target: the guest's bias does not apply
  }
  list->setStencilReference(d.state.stencil.stencilref);  // the pipeline's stencil test is off (HdrToneMap::VariantKey): any value does, the dynamic state must be set
  const DrawGeometry& g = d.geometry;
  if (g.slot_count) {
    list->setVertexBuffers(0, g.vertex_views.data(), g.slot_count, d.input_layout->slots.data());
  }
  if (g.indexed) {
    list->setIndexBuffer(&g.index_view);
    list->drawIndexedInstanced(g.count, 1, g.first, g.base_vertex, 0);
  } else {
    list->drawInstanced(g.count, 1, g.first, 0);
  }
  // The pass ends here: the next draw of the game opens its own, and the marker needs none open.
  list->setFramebuffer(nullptr);
  ResetListState();
  marked_framebuffer_ = nullptr;
  hdr_tone_->Duplicated(d.hdr_action);
  return true;
}

void Scene::RecordToneCapture(const PreparedDraw& d, plume::RenderCommandList* list) {
  if (!d.tone_capture_pipeline || !capture_passes_ || !list ||
      !larecomp::settings::mcla_capture_tone_curve.Get()) return;
  tone_capture_valid_ = false;
  if (!capture_passes_->EnsureImage(tone_capture_target_, d.tone_capture_width, d.tone_capture_height,
                                   plume::RenderFormat::R16G16B16A16_FLOAT, "tone curve capture")) return;
  list->setFramebuffer(nullptr);
  ResetListState();
  marked_framebuffer_ = nullptr;
  for (uint32_t i = 0; i < 2; ++i) {
    if (tone_capture_target_.layout != plume::RenderTextureLayout::COLOR_WRITE) {
      list->barriers(plume::RenderBarrierStage::GRAPHICS,
                     plume::RenderTextureBarrier(tone_capture_target_.texture.get(), plume::RenderTextureLayout::COLOR_WRITE));
      tone_capture_target_.layout = plume::RenderTextureLayout::COLOR_WRITE;
    }
    list->setFramebuffer(tone_capture_target_.framebuffer.get());
    list->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 0.0f));
    list->setGraphicsPipelineLayout(layout_->layout());
    list->setGraphicsDescriptorSet(heap_->texture_set(), 0);
    list->setGraphicsDescriptorSet(heap_->texture_set(), 1);
    list->setGraphicsDescriptorSet(heap_->texture_set(), 2);
    list->setGraphicsDescriptorSet(heap_->sampler_set(), 3);
    list->setPipeline(d.tone_capture_pipeline);
    if (ActiveBackend() == Backend::kD3D12) {
      list->setGraphicsRootDescriptor(d.vs_constants.reference(), GuestLayout::kVertexConstants);
      list->setGraphicsRootDescriptor(d.ps_constants.reference(), GuestLayout::kPixelConstants);
      list->setGraphicsRootDescriptor(d.tone_capture_shared[i].reference(), GuestLayout::kSharedConstants);
    } else {
      const uint64_t addresses[3] = {d.vs_constants.device_address, d.ps_constants.device_address,
                                     d.tone_capture_shared[i].device_address};
      list->setGraphicsPushConstants(0, addresses, 0, sizeof(addresses));
    }
    list->setViewports(&d.viewport.viewport, 1);
    list->setScissors(&d.scissor, 1);
    if (pipelines_->dynamic_depth_bias()) list->setDepthBias(0.0f, 0.0f, 0.0f);
    list->setStencilReference(d.state.stencil.stencilref);
    const DrawGeometry& geometry = d.geometry;
    if (geometry.slot_count)
      list->setVertexBuffers(0, geometry.vertex_views.data(), geometry.slot_count, d.input_layout->slots.data());
    if (geometry.indexed) {
      list->setIndexBuffer(&geometry.index_view);
      list->drawIndexedInstanced(geometry.count, 1, geometry.first, geometry.base_vertex, 0);
    } else {
      list->drawInstanced(geometry.count, 1, geometry.first, 0);
    }
    list->setFramebuffer(nullptr);
    HostImage& snapshot = i == 0 ? tone_capture_input_ : tone_capture_output_;
    if (!SnapshotVisualSource(list, *capture_passes_, VisualSource::Image(&tone_capture_target_), snapshot)) {
      ResetListState();
      return;
    }
  }
  ResetListState();
  tone_capture_stamp_ = d.tone_capture_stamp;
  tone_capture_constants_ = d.tone_capture_constants;
  tone_capture_valid_ = true;
}

void Scene::PrepareUpscalerMask(PreparedDraw& d, const PipelineInputs& inputs,
                                UpscalerMasks::Kind kind) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kUpscalerMask);
  // Only in a frame an upscaler works on (nothing else reads the masks), before its anchor: the draws
  // are before the motion blur draw.
  const TemporalSystem::FrameState& fr = temporal_->frame();
  if (!UpscalerRunning() || fr.anchor_seen || fr.composite_seen) {
    return;
  }
  UpscalerMasks& masks = temporal_->masks();
  // The play view of the main view, with its depth (the second draw has the game's depth test, so a
  // draw with no depth target is left out), a draw that covers it whole as the world's draws do (the
  // gate of temporal.cpp EvaluateGate): the coverage image is the render size, whatever size its
  // draw's viewport is, so a draw that does not cover the view is left out.
  if (d.key.depth_format == 0) {
    masks.Skipped(UpscalerMasks::Skip::kNoDepth);
    return;
  }
  const EdramKey color = ColorEdramKey(d.state, 0);
  const EdramKey depth = DepthKey(d);
  const temporal::MainMatch match = temporal::MatchMainView(&color, &depth);
  if (!match || !temporal::IsPlayView(match.samples)) {
    return;  // another view's draw: not counted
  }
  // Only draws that blend: a draw the game writes opaque changes nothing that a layer's mask is for.
  if (!UnpackBlend(d.key.blend[0]).blendEnabled) {
    masks.Skipped(UpscalerMasks::Skip::kNotBlended);
    return;
  }
  if (d.viewport.viewport.width + 0.5f < float(d.scale.Edge(temporal::kMainPitch))) {
    masks.Skipped(UpscalerMasks::Skip::kSizeOrSamples);
    return;
  }
  // The samples of the view: 1 under an upscaler, and the player's level with
  // mcla_gpu_msaa_with_upscaler, when the second draw is into a coverage image with as many samples
  // as the game's depth (upscaler_masks.h). A multisampled view with the lever off is a few frames of
  // a level or path change (msaa_level.h): left out, counted apart, as before.
  switch (upscaler_mask_plan::ForView(d.key.sample_count, MsaaKeptUnderUpscaler())) {
    case upscaler_mask_plan::Verdict::kDraw:
      break;
    case upscaler_mask_plan::Verdict::kMultisampled:
      masks.Skipped(UpscalerMasks::Skip::kMultisampled);
      return;
    case upscaler_mask_plan::Verdict::kBadSamples:
      masks.Skipped(UpscalerMasks::Skip::kSizeOrSamples);
      return;
  }
  PipelineKey variant;
  UpscalerMasks::VariantKey(d.key, &variant);
  // With the lever on the pipeline follows the host MSAA level like the game's own (a level change
  // makes the copies at the new count in the background, so the masks are not missing for the frames
  // after a change of the MSAA row); off, it is not a level's pipeline (no copies are made for the
  // frames of a path change): 1 sample.
  PipelineInputs variant_inputs = inputs;
  if (!MsaaKeptUnderUpscaler()) {
    variant_inputs.msaa_guest_samples = 0;
  }
  // A pipeline nobody made yet is built in the background: the second draw waits for it (the frame
  // has less of a mask), the game's own draw does not. Not while a capture runs (sync_builds.h).
  const Deferral deferral{&Scene::AlwaysMaySkip, nullptr, sync_builds::Kind::kUpscalerMask};
  bool pending = false;
  d.mask_pipeline = pipelines_->Get(variant, variant_inputs, &deferral, &pending);
  if (d.mask_pipeline) {
    d.mask_kind = kind;
  } else {
    masks.Skipped(UpscalerMasks::Skip::kPipelinePending);
  }
}

// CHECK: the cost of the render pass switches (the game's framebuffer, the coverage image's own for the
// layer's first clear, the coverage image with the game's depth, the game's again) a second draw makes
// on Vulkan, on a card with little power, in a frame with hundreds of particle draws. PassTiming
// separates the identified rain shaders; consecutive second draws could be batched behind the last of a run of
// draws of the families if it shows.
void Scene::RecordUpscalerMask(const PreparedDraw& d, plume::RenderCommandList* list,
                               uint64_t ps_identity) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kUpscalerMask);
  UpscalerMasks& masks = temporal_->masks();
  const UpscalerMasks::Layer layer = UpscalerMasks::LayerOf(d.mask_kind);
  const uint32_t width = uint32_t(std::lround(d.viewport.viewport.width));
  const uint32_t height = uint32_t(std::lround(d.viewport.viewport.height));
  // The game's depth, as the draw just used it (Record moved it to DEPTH_WRITE): the second draw tests
  // against it and writes none (the pipeline's key), so what the game's draw left in it stays.
  EdramTargets::Target* depth = edram_->Find(DepthKey(d));
  if (!depth || !depth->texture || depth->layout != plume::RenderTextureLayout::DEPTH_WRITE) {
    masks.Skipped(UpscalerMasks::Skip::kNoDepth);
    return;
  }
  // The coverage image takes the samples of the game's depth, which are the draw's own (the pipeline
  // was made at them): a framebuffer has one count for all its attachments.
  if (!upscaler_mask_plan::FramebufferAgrees(depth->host_samples, d.key.sample_count) ||
      depth->scale.Edge(depth->width) < width || depth->scale.Edge(depth->height) < height) {
    masks.Skipped(UpscalerMasks::Skip::kSizeOrSamples);
    return;
  }
  bool clear = false;
  HostImage* image = masks.Target(layer, width, height, depth->host_samples, &clear);
  plume::RenderFramebuffer* framebuffer =
      image ? masks.DepthFramebuffer(layer, *edram_, *depth) : nullptr;
  if (!framebuffer) {
    masks.Skipped(UpscalerMasks::Skip::kNoImage);
    return;
  }
  pass_timing_->Mark(list, UpscalerMasks::IsRainShader(ps_identity) ? "upscaler rain mask draws"
                                                                  : "upscaler mask draws");
  // The layout change happens outside the game's render pass.
  if (image->layout != plume::RenderTextureLayout::COLOR_WRITE) {
    list->setFramebuffer(nullptr);
    list->barriers(plume::RenderBarrierStage::GRAPHICS,
                   plume::RenderTextureBarrier(image->texture.get(),
                                               plume::RenderTextureLayout::COLOR_WRITE));
    image->layout = plume::RenderTextureLayout::COLOR_WRITE;
  }
  if (clear) {
    // No coverage anywhere: the layer's first draw of the frame, or a new image (a new colour target
    // is also initialised before it is drawn into, D3D12 debug layer id 1422).
    // CHECK: clear only color in the depth-attached framebuffer, which fits the whole coverage
    // image. Compare the depth/stencil attachments and mask coverage before and after this change.
    list->setFramebuffer(larecomp::settings::mcla_gpu_upscaler_inputs_lean.Get()
                             ? framebuffer
                             : image->framebuffer.get());
    list->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 0.0f));
  }
  list->setFramebuffer(framebuffer);
  // Everything the game's draw bound, set again: the list's own state is not trusted across the
  // framebuffer switch, and the list state is forgotten afterwards (ResetListState below).
  list->setGraphicsPipelineLayout(layout_->layout());
  list->setGraphicsDescriptorSet(heap_->texture_set(), 0);
  list->setGraphicsDescriptorSet(heap_->texture_set(), 1);
  list->setGraphicsDescriptorSet(heap_->texture_set(), 2);
  list->setGraphicsDescriptorSet(heap_->sampler_set(), 3);
  list->setPipeline(d.mask_pipeline);
  if (ActiveBackend() == Backend::kD3D12) {
    list->setGraphicsRootDescriptor(d.vs_constants.reference(), GuestLayout::kVertexConstants);
    list->setGraphicsRootDescriptor(d.ps_constants.reference(), GuestLayout::kPixelConstants);
    list->setGraphicsRootDescriptor(d.shared_constants.reference(), GuestLayout::kSharedConstants);
  } else {
    const uint64_t addresses[3] = {d.vs_constants.device_address, d.ps_constants.device_address,
                                   d.shared_constants.device_address};
    list->setGraphicsPushConstants(0, addresses, 0, sizeof(addresses));
  }
  list->setViewports(&d.viewport.viewport, 1);
  list->setScissors(&d.scissor, 1);
  if (pipelines_->dynamic_depth_bias()) {
    list->setDepthBias(float(d.bias.constant), 0.0f, d.bias.slope);  // the game's, as Record sets it
  }
  list->setStencilReference(d.state.stencil.stencilref);  // the game's, as Record sets it: the mask pipeline keeps the game's stencil test
  const DrawGeometry& g = d.geometry;
  if (g.slot_count) {
    list->setVertexBuffers(0, g.vertex_views.data(), g.slot_count, d.input_layout->slots.data());
  }
  if (g.indexed) {
    list->setIndexBuffer(&g.index_view);
    list->drawIndexedInstanced(g.count, 1, g.first, g.base_vertex, 0);
  } else {
    list->drawInstanced(g.count, 1, g.first, 0);
  }
  // The pass ends here: the next draw of the game opens its own.
  list->setFramebuffer(nullptr);
  ResetListState();
  marked_framebuffer_ = nullptr;
  masks.Drawn(d.mask_kind);
}

// ---------------------------------------------------------------------------
// draws
// ---------------------------------------------------------------------------

void Scene::PrefetchTextures(uint64_t sequence, const uint8_t* payload) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kDrawPrefetch);
  if (!textures_ || !shaders_.attached()) {
    return;
  }
  const DrawView view(payload);
  const DrawRecord& r = view.record();
  if (!prefetch_vs_ || prefetch_vs_identity_ != r.vs_identity) {
    prefetch_vs_ = shaders_.Find(r.vs_identity);
    prefetch_vs_identity_ = r.vs_identity;
  }
  if (!prefetch_vs_) {
    return;
  }
  uint32_t fetch_mask = prefetch_vs_->texture_fetch_mask;
  if ((r.flags & kDrawNoPixelShader) == 0) {
    if (!prefetch_ps_ || prefetch_ps_identity_ != r.ps_identity) {
      prefetch_ps_ = shaders_.Find(r.ps_identity);
      prefetch_ps_identity_ = r.ps_identity;
    }
    if (prefetch_ps_) {
      fetch_mask |= prefetch_ps_->texture_fetch_mask;
    }
  }
  for (uint32_t mask = fetch_mask; mask != 0; mask &= mask - 1) {
    uint32_t dwords[6];
    view.FetchGroup(uint32_t(std::countr_zero(mask)), dwords);
    textures_->Prefetch(dwords, sequence);
  }
}

// The EDRAM classification also identifies the guest's side-view draws.
static cpu_timing::Section SideViewTiming(const XenosState& state, uint32_t size_bits) {
  using cpu_timing::Section;
  SideView side = SideView::kNone;
  if (state.mode.edram_mode != xe::EDRAMMode::kDepthOnly && state.color[0].bound) {
    side = side_views::Classify(ColorEdramKey(state, 0), size_bits);
  }
  if (side == SideView::kNone && state.depth_bound) {
    side = side_views::Classify(DepthEdramKey(state), size_bits);
  }
  switch (side) {
    case SideView::kEnv: return Section::kEnvironment;
    case SideView::kReflection: return Section::kPlanar;
    case SideView::kShadow: return Section::kShadowView;
    case SideView::kUiMap: return Section::kUiView;
    default: return Section::kCount;
  }
}

static mc::frame::PictureVersion PictureVersionOf(const ResolveCache::Product* product) {
  if (!product || product->coverage.empty() || !product->coverage[0].complete()) {
    return {};
  }
  return {reinterpret_cast<uintptr_t>(product), product->writes, product->coverage[0].last_write_frame};
}

void Scene::NotePresentedPicture(const TextureFetch& front) {
  mc::frame::PictureVersion version;
  if (front.is_texture) {
    resolve_->Sync();
    version = PictureVersionOf(resolve_->Find(front.key, front.image_base_page));
  }
  last_picture_is_scene_ = mc::frame::IsScenePicture(last_frame_had_scene_, version,
                                                    scene_picture_, copied_picture_);
  scene_picture_ = last_picture_is_scene_ ? version : mc::frame::PictureVersion{};
  copied_picture_ = {};
  picture_copy_target_.reset();
}

void Scene::NotePictureDraw(const DrawView& view, const PreparedDraw& draw) {
  // During a part load the game draws a fullscreen bitmap of the previous
  // front buffer and resolves it into the other swap buffer. Follow that copy
  // only while its input is the pictured scene's exact resolve version.
  picture_copy_target_.reset();
  const DrawRecord& record = view.record();
  constexpr uint64_t kBitmapVs = 0xF8B6972A1D56B354ull;
  constexpr uint64_t kBitmapPs = 0x5CA2EECD341441FFull;
  const XenosState& state = draw.state;
  if (record.kind != DrawKind::kInline || record.vs_identity != kBitmapVs ||
      record.ps_identity != kBitmapPs || draw.key.color_count != 1 ||
      (state.scissor_tl & 0x7FFF7FFFu) != 0 || (state.scissor_br & 0x7FFFu) < 1280 ||
      ((state.scissor_br >> 16) & 0x7FFFu) < 720 || !draw.ps ||
      !std::has_single_bit(draw.ps->texture_fetch_mask)) {
    return;
  }
  uint32_t words[6];
  view.FetchGroup(std::countr_zero(draw.ps->texture_fetch_mask), words);
  const TextureFetch fetch = ReadTextureFetch(words);
  if (fetch.is_texture && fetch.key.width == 1280 && fetch.key.height == 720 &&
      PictureVersionOf(resolve_->Find(fetch.key, fetch.image_base_page)) == scene_picture_) {
    picture_copy_target_ = ColorEdramKey(state, 0);
  }
}

void Scene::OnDraw(const uint8_t* payload, plume::RenderCommandList* list, bool held_radar) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kDraw);
  // The prepare statistic sums the time of every draw: one draw in seven is timed and counted seven times (render_cpu.h), not
  // every draw (two TSC reads, 7 ns each, on ~3800 draws a frame).
  const bool timed = draw_sampler_.Take();
  const uint64_t c0 = timed ? cycles::Now() : 0;
  LapStart();
  const DrawView view(payload);
  const DrawRecord& r = view.record();
  ++window_.draws;
  if (cascade_schedule::TileBit(r.sun_cascade)) ++window_.shadow_draws[r.sun_cascade - 1];
  if (watch::Active() || larecomp::vinyl_trace::Enabled()) {
    watch::OnDraw(r.ps_identity);
  }
  if (draw_census_.active()) {
    draw_census_.OnDraw(r.ps_identity, r.count);
  }

  ConstantBanks::Check check;
  cpu_timing::Scope bank_time(cpu_timing::Section::kBanks);
  const ConstantBanks::Banks& banks = banks_.Apply(view, &check);
  bank_time.Stop();
  Lap(Stage::kBanks);
  if (check.done) {
    ++window_.bank_checks;
    if (!check.vs_matches || !check.ps_matches) {
      ++window_.bank_mismatches;
      if (mismatches_logged_ < 8) {
        ++mismatches_logged_;
        REXLOG_ERROR("[gpu] scene: the rebuilt {}{}{} bank of device {:#010x} differs from the "
                     "guest's own hash (draws keep using the rebuilt bank)",
                     check.vs_matches ? "" : "VS", (!check.vs_matches && !check.ps_matches) ? "+" : "",
                     check.ps_matches ? "" : "PS", r.device);
      }
    }
  }

  if (held_radar) return;  // Later draws still need every constant bank delta.

  // Consume the bank deltas even when the view is unavailable and the HUD mirror is hidden.
  //
  if (mirror_view_ && mirror_view_->suppressing()) {
    ++window_.no_effect[size_t(NoEffect::kCulled)];
    return;
  }

  // The scene phase of the frame ends at the game's motion blur draw (the anchor), which comes
  // after the main view's last draw (EdramTargets::DepthLayer).
  if (r.ps_identity == temporal::kAnchorPs && r.vs_identity == temporal::kAnchorVs) {
    edram_->SetScenePhase(false);
    preset_anchor_ = true;
    NoteAnchorCut(banks);  // a cut the scene camera asked for: before the histories look at the frame
    if (screen_ && screen_->tracking()) {
      screen_->OnAnchor(banks);  // this frame's camera into the shared camera history (screen_shared.h), before the effects that ask it for the cameras (the car self-reflection's)
    }
    if (ao_ && ao_->wants_draws()) {
      ao_->OnAnchor(banks, anchor_cut_);  // this frame's camera: the next frame's occlusion uses its lens
    }
    if (shafts_ && shafts_->wants_draws()) {
      shafts_->OnAnchor(banks);  // ... and the next frame's sun shafts place the sun by it
    }
    if (clouds_ && clouds_->wants_draws()) {
      clouds_->OnAnchor(banks);
    }
    if (vol_ && vol_->wants_draws()) {
      vol_->OnAnchor(banks);  // ... and the next frame's volumetric light has its lens and its pose by it
    }
    if (car_refl_ && car_refl_->wants_draws()) {
      car_refl_->OnAnchor(banks, anchor_cut_);  // ... and the next frame's car paint reprojects into this frame's history by it
    }
    if (car_dump_ && car_dump_->frame_open()) {
      const bool lens_agrees = !anchor_cut_ && screen_ && screen_->Cameras().LensAgrees(screen_->frame_count());
      car_dump_->OnAnchor(banks, lens_agrees);  // ... and the car dump projects the frame's triangles by it
    }
    if (car_shadow_) {
      car_shadow_->OnAnchor();  // ... and a depth copy after it is not the car shadow map's trigger
    }
    if (local_shadow_) {
      local_shadow_->OnAnchor();  // ... nor the headlight shadow maps'
    }
    if (car_rt_) {
      car_rt_->OnAnchor(banks, anchor_cut_);  // ... and the car ray tracing's trigger is behind us; the camera goes to the scene service (a frame without the car is placed by it)
    }
    if (gi_integration_ && anchor_cut_) {
      gi_integration_->NoteRequestedCut();  // ... and the probe field and the bounce light's pixel history start again at the next frame's start (a cut under the field's own 200 m step)
    }
    if (gbuffer_ && (gbuffer_->tracking() || gbuffer_->tracks_pause_fx())) {
      gbuffer_->OnAnchor(banks.ps.data());  // ... and the next frame's G-buffer writers have the camera for the derivative normal (with or without an upscaler)
    }
  }

  bool mirror_draw = false;  // a prepared draw into the rear view mirror's rectangle (mirror_draws.h)
  if (!list) {
    CountSkip(Skip::kDeviceLost, r, "");
  } else {
    PreparedDraw d;
    bool no_effect = false;
    NoEffect no_effect_reason = NoEffect::kNoTarget;
    std::string detail;
    const Skip skip = Prepare(view, banks, d, &no_effect, &no_effect_reason, &detail);
    if (no_effect) {
      ++window_.no_effect[size_t(no_effect_reason)];
    } else if (skip != Skip::kCount) {
      CountSkip(skip, r, detail);
    } else if (r.vs_identity == car_body_shadow::kDecalVs && r.ps_identity == car_body_shadow::kDecalPs &&
               ao_ && ao_->ChecksCarBodyDecals() &&
               !(mirror_view_ && mirror_view_->redirecting()) && d.key.color_count == 1 &&
               !d.state.depth_control.z_write_enable &&
               (!d.state.depth_control.stencil_enable || !StencilWrites(d.state)) &&
               [&] {
                 const EdramKey color = ColorEdramKey(d.state, 0);
                 const EdramKey depth = DepthKey(d);
                 const auto blend = UnpackBlend(d.key.blend[0]);
                 constexpr uint8_t rgb = uint8_t(plume::RenderColorWriteEnable::RED) |
                                         uint8_t(plume::RenderColorWriteEnable::GREEN) |
                                         uint8_t(plume::RenderColorWriteEnable::BLUE);
                 return temporal::MatchMainView(&color, &depth) && blend.blendEnabled &&
                        blend.renderTargetWriteMask == rgb && blend.blendOp == plume::RenderBlendOperation::ADD &&
                        blend.srcBlend == plume::RenderBlend::SRC_ALPHA && blend.dstBlend == plume::RenderBlend::INV_SRC_ALPHA;
               }() && ao_->SkipCarBodyDecal(r.body_decal_key)) {
      ++window_.no_effect[size_t(NoEffect::kCulled)];
    } else if (vol_ && vol_->SkipsLightCones() &&
               UpscalerMasks::KindOf(r.vs_identity, r.ps_identity) == UpscalerMasks::Kind::kLightVolume) {
      // The game's cone mesh under a lamp (xrage_spotlightfog): the volumetric light of this frame holds the same lamps, with depth and a medium
      // (mcla_gpu_vol_keep_cones draws both). Not recorded; counted with the culled draws.
      ++window_.no_effect[size_t(NoEffect::kCulled)];
    } else if (r.traffic_cascade && [&] {
                 const car_dump::CarMatrices m = car_dump::DecodeCarMatrices(banks.vs.data());
                 return traffic_shadow::PartDrawnElsewhere(m.bone_valid, m.palette.m[3][0], m.palette.m[3][1], m.palette.m[3][2]);
               }()) {
      ++window_.no_effect[size_t(NoEffect::kCulled)];
    } else {
      ++window_.prepared;
      // The rear view mirror's draws (mirror_draws.h) are told by their viewport for the census; with mcla_gpu_mirror_class they also stay out of
      // the per-draw consumers of the main view, which would take a second camera's draw for the main view's.
      // Between the guest's two markers of a redirected phase (mirror_view.h) every draw is the mirror's, whatever its viewport.
      const bool mirror_redirected = mirror_view_ && mirror_view_->redirecting();
      mirror_draw = mirror_redirected ||
                    (mirror_rect_.valid() &&
                     mirror_draws::MatchesViewport(mirror_rect_, d.viewport.viewport.x, d.viewport.viewport.y, d.viewport.viewport.width,
                                                   d.viewport.viewport.height, d.scale.n));
      if (mirror_draw) {
        ++window_.mirror_prepared;
        mirror_frame_seen_ = true;
      }
      const bool consumers = !(mirror_draw && mirror_class_) && !mirror_redirected;  // a draw into the view is a second camera's: never the main view's effects' (whatever mcla_gpu_mirror_class says)
      if (sample_env_light_ && consumers && d.key.color_count != 0 && (d.key.depth & 2u) != 0) {
        const EdramKey color = ColorEdramKey(d.state, 0);
        if (temporal::MatchMainView(&color, nullptr).color) {
          // Same scene-light inputs the AO reads (PS c26 ambient and c39 sun).
          const auto luma = [&](uint32_t slot) {
            float result = 0.0f;
            constexpr float weights[] = {0.2126f, 0.7152f, 0.0722f};
            for (uint32_t i = 0; i < 3; ++i) {
              const float value = std::bit_cast<float>(LoadBe32(banks.ps.data() + slot * 16 + i * 4));
              if (!(value >= 0.0f && value <= 16.0f)) return -1.0f;
              result += weights[i] * value;
            }
            return result;
          };
          const float ambient = luma(26);
          const float sun = luma(39);
          if (ambient > 0.0f && sun >= 0.0f) {
            env_hold::g_brightness.store(ambient + sun, std::memory_order_relaxed);
            sample_env_light_ = false;
          }
        }
      }
      if (!consumers) {
        ++window_.mirror_class_skips;
      }
      if (consumers && ((ao_ && ao_->wants_draws()) || (shafts_ && shafts_->wants_draws()) || (vol_ && vol_->wants_draws()) ||
                        (clouds_ && clouds_->wants_draws()) ||
                        (screen_ && screen_->tracking()) || (ssr_ && ssr_->wants_draws()) || (local_lights_ && local_lights_->wants_draws()) ||
                        (car_refl_ && car_refl_->wants_draws()) || (car_dump_ && car_dump_->wants_draws()) ||
                        (car_frame_ && car_frame_->wants_draws()) || (headlights_ && headlights_->wants_draws()))) {
        NoteAmbientOcclusion(banks, d, r.vs_identity, r.ps_identity, view);
      }
      if (consumers && local_shadow_ && local_shadow_->wants_draws()) {
        NoteLocalShadow(banks, last_shared_, d);
      }
      if (d.ui_layer != FrameLayers::DrawAction::kNone) {
        UiLayersBeforeDraw(d.ui_layer, list);
      }
      bool empty = false;
      const Skip recorded = Record(d, r, list, &empty, &detail);
      if (empty) {
        ++window_.no_effect[size_t(NoEffect::kEmptyScissor)];
      } else if (recorded != Skip::kCount) {
        CountSkip(recorded, r, detail);
      } else {
        ++window_.recorded;
        if (!scene_marker_seen_ && scene_picture_.valid() &&
            (picture_copy_target_ || r.kind == DrawKind::kInline)) {
          NotePictureDraw(view, d);
        }
        if (mirror_draw) {
          ++window_.mirror_recorded;
        }
        ++draws_since_flush_;
        const bool hdr_drawn = d.hdr_action != HdrToneMap::Action::kNone && RecordHdrDuplicate(d, list);
        if (d.tone_capture_pipeline && (!d.tone_capture_constants.hdr || hdr_drawn)) RecordToneCapture(d, list);
        if (d.mask_pipeline) {
          RecordUpscalerMask(d, list, r.ps_identity);
        }
        if (mirror_view_ && mirror_view_->Stamped() && r.ps_identity == temporal::kAnchorPs && r.vs_identity == temporal::kAnchorVs) {
          KeepMirrorSharp(d, list);
        }
      }
    }
  }
  if (timed) {
    const uint64_t spent = draw_sampler_.Scale(cycles::Now() - c0);
    window_.prepare_cycles += spent;
    if (cascade_schedule::TileBit(r.sun_cascade)) window_.shadow_prepare_cycles[r.sun_cascade - 1] += spent;
    if (mirror_draw) {
      window_.mirror_cycles += spent;
    }
  }
}

Scene::Skip Scene::Prepare(const DrawView& view, const ConstantBanks::Banks& banks,
                           PreparedDraw& d, bool* no_effect, NoEffect* no_effect_reason,
                           std::string* detail) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kPrepare);
  if (!edram_ || !pipelines_) {
    return Skip::kDeviceLost;
  }
  const DrawRecord& r = view.record();
  d.target_size_bits = r.target_size_bits;
  if (r.flags & kDrawVsUnreadable) return Skip::kVsUnreadable;
  if (r.flags & kDrawPsUnreadable) return Skip::kPsUnreadable;
  if (r.flags & (kDrawDeclUnreadable | kDrawDeclTooLong)) return Skip::kDeclUnreadable;
  if (r.kind == DrawKind::kIndexed && (r.flags & kDrawIndexUnreadable)) {
    return Skip::kIndexUnreadable;
  }
  if (r.kind == DrawKind::kInline) {
    if (r.flags & kDrawInlineUnreadable) return Skip::kInlineUnreadable;
    if (r.flags & kDrawInlineUnterminated) return Skip::kInlineUnterminated;
  }
  // The state: the last draw's when its window R and surfaces repeat.
  cpu_timing::Scope decode_time(cpu_timing::Section::kDecode);
  StateMemo& memo = state_memo_;
  ++memo_tries_[size_t(Memo::kState)];
  const bool state_same = memo.valid && r.device == memo.device &&
                          std::memcmp(r.registers, memo.registers, sizeof(r.registers)) == 0 &&
                          std::memcmp(r.surfaces, memo.surfaces, sizeof(r.surfaces)) == 0;
  if (state_same) {
    ++memo_hits_[size_t(Memo::kState)];
    d.state = memo.state;
  } else {
    d.state = DecodeXenosState(view);
    memo.valid = true;
    memo.device = r.device;
    std::memcpy(memo.registers, r.registers, sizeof(r.registers));
    std::memcpy(memo.surfaces, r.surfaces, sizeof(r.surfaces));
    memo.state = d.state;
    memo.formats_valid = false;
    memo.key_valid = false;
    memo.draw_scale_valid = false;
    memo.constants_valid = false;
  }
  decode_time.Stop();
  const XenosState& s = d.state;
  cpu_timing::Section side_section = cpu_timing::Section::kCount;
  if (cpu_timing::Enabled()) {
    side_section = mirror_view_ && mirror_view_->redirecting() ?
        cpu_timing::Section::kMirrorPrepare : SideViewTiming(s, r.target_size_bits);
  }
  const cpu_timing::Scope view_time(side_section);

  d.primitive = HostPrimitiveFor(r.primitive);
  if (d.primitive.conversion == PrimitiveConversion::kUnsupported) {
    *detail = PrimitiveName(r.primitive);
    return Skip::kPrimitive;
  }

  // Targets. Depth only: no colour target and no pixel shader (pipelines.h).
  const bool depth_only = s.mode.edram_mode == xe::EDRAMMode::kDepthOnly;
  bool any_color = false;
  if (!depth_only) {
    for (const ColorTargetState& t : s.color) {
      any_color |= t.bound;
    }
  }
  if (!any_color && !s.depth_bound) {
    *no_effect = true;
    *no_effect_reason = NoEffect::kNoTarget;
    return Skip::kCount;
  }
  plume::RenderFormat color_formats[kColorTargetCount] = {};
  plume::RenderFormat depth_format = plume::RenderFormat::UNKNOWN;
  if (state_same && memo.formats_valid) {
    std::memcpy(color_formats, memo.color_formats, sizeof(color_formats));
    depth_format = memo.depth_format;
  } else {
    if (!depth_only) {
      for (uint32_t i = 0; i < kColorTargetCount; ++i) {
        if (!s.color[i].bound) {
          continue;
        }
        const format::Mapping m = format::ColorTargetFormat(uint32_t(s.color[i].format));
        if (m.status != format::Status::kOk) {
          *detail = std::format("RT{} {} ({})", i, m.guest_name, format::StatusName(m.status));
          return Skip::kTargetFormat;
        }
        color_formats[i] = m.format;
      }
    }
    if (s.depth_bound) {
      const format::Mapping m = format::DepthTargetFormat(uint32_t(s.depth_format));
      if (m.status != format::Status::kOk) {
        *detail = std::format("depth {} ({})", m.guest_name, format::StatusName(m.status));
        return Skip::kTargetFormat;
      }
      depth_format = m.format;
    }
    std::memcpy(memo.color_formats, color_formats, sizeof(color_formats));
    memo.depth_format = depth_format;
    memo.formats_valid = true;
  }
  Lap(Stage::kDecode);

  // Shaders (the last draw's when the identity repeats).
  ++memo_tries_[size_t(Memo::kVertexShader)];
  if (vs_memo_ && r.vs_identity == vs_memo_identity_) {
    ++memo_hits_[size_t(Memo::kVertexShader)];
    d.vs = vs_memo_;
  } else {
    d.vs = shaders_.Find(r.vs_identity);
    if (d.vs) {
      vs_memo_identity_ = r.vs_identity;
      vs_memo_ = d.vs;
    }
  }
  if (!d.vs) {
    *detail = std::format("{:016X}", r.vs_identity);
    return Skip::kVsNotInPack;
  }
  if (d.vs->stage != ShaderStore::Stage::kVertex) {
    *detail = std::format("VS {:016X}", r.vs_identity);
    return Skip::kStageMismatch;
  }
  if (!depth_only && (r.flags & kDrawNoPixelShader) == 0) {
    ++memo_tries_[size_t(Memo::kPixelShader)];
    if (ps_memo_ && r.ps_identity == ps_memo_identity_) {
      ++memo_hits_[size_t(Memo::kPixelShader)];
      d.ps = ps_memo_;
    } else {
      d.ps = shaders_.Find(r.ps_identity);
      if (d.ps) {
        ps_memo_identity_ = r.ps_identity;
        ps_memo_ = d.ps;
      }
    }
    if (!d.ps) {
      *detail = std::format("{:016X}", r.ps_identity);
      return Skip::kPsNotInPack;
    }
    if (d.ps->stage != ShaderStore::Stage::kPixel) {
      *detail = std::format("PS {:016X}", r.ps_identity);
      return Skip::kStageMismatch;
    }
  }

  // Input layout. Inline vertices carry their stride in the record (the
  // device's stride table is zero for them). A stride the
  // table's byte (dwords) cannot hold is left out here and refused by the
  // geometry (GeometryCache::Result::kInlineLayout), never drawn with 0.
  uint8_t strides[guest::kStreamCount];
  std::memcpy(strides, r.stream_strides, sizeof(strides));
  if (r.kind == DrawKind::kInline && r.inline_stride % 4 == 0 && r.inline_stride / 4 <= 0xFF) {
    for (uint32_t k = 0; k < r.decl_count; ++k) {
      const nfx::DeclarationElement e = nfx::ReadDeclarationElement(view.decl_records(), k);
      if (e.stream == 0xFF) {
        break;
      }
      if (e.stream < guest::kStreamCount) {
        strides[e.stream] = uint8_t(r.inline_stride / 4);
      }
    }
  }
  d.input_layout = input_layouts_.Get(*d.vs, view.decl_records(), r.decl_count, strides,
                                     layout_two_way_);
  if (!d.input_layout) {
    return Skip::kInputLayout;
  }
  if (d.input_layout->problems != 0) {
    *detail = std::format("VS {:016X}, {} problem(s)", r.vs_identity, d.input_layout->problems);
    return Skip::kInputLayout;
  }
  Lap(Stage::kShaders);

  // Geometry: vertex and index data, and the final host topology (an indexed
  // strip whose restart differs from the host's becomes a list).
  const bool computed_fetch = (d.vs->flags & ShaderStore::kComputedFetchIndex) != 0;
  const GeometryCache::Result geometry = geometry_->Prepare(
      view, s, *d.input_layout, d.primitive, computed_fetch, d.geometry, detail, list_);
  if (d.geometry.list_state_changed) {
    // A stream built on the GPU recorded its compute pass: the
    // draw binds everything again.
    ResetListState();
    marked_framebuffer_ = nullptr;
  }
  if (geometry != GeometryCache::Result::kOk) {
    ++window_.geometry_results[size_t(geometry)];
    if (geometry == GeometryCache::Result::kEmpty) {
      *no_effect = true;
      *no_effect_reason = NoEffect::kNoPrimitive;
      return Skip::kCount;
    }
    *detail = std::string(GeometryCache::ResultName(geometry)) +
              (detail->empty() ? std::string() : ": " + *detail);
    return Skip::kGeometry;
  }
  Lap(Stage::kGeometry);

  // Pipeline. The key is the last draw's for the same state, shaders, layout
  // and topology; BuildKey reads nothing else.
  PipelineInputs inputs{d.vs, d.ps, d.input_layout};
  const bool polygonal = IsPolygonal(r.primitive);
  KeyResult key_result;
  if (state_same && memo.key_valid && memo.key_vs == d.vs && memo.key_ps == d.ps &&
      memo.key_layout == d.input_layout && memo.key_topology == d.geometry.topology &&
      memo.key_polygonal == polygonal) {
    d.key = memo.key;
    d.bias = memo.bias;
    key_result = KeyResult::kOk;
  } else {
    key_result = pipelines_->BuildKey(s, inputs, d.geometry.topology, polygonal, color_formats,
                                      depth_format, d.key, d.bias);
    if (key_result == KeyResult::kOk) {
      memo.key_valid = true;
      memo.key_vs = d.vs;
      memo.key_ps = d.ps;
      memo.key_layout = d.input_layout;
      memo.key_topology = d.geometry.topology;
      memo.key_polygonal = polygonal;
      memo.key = d.key;
      memo.bias = d.bias;
    }
  }
  switch (key_result) {
    case KeyResult::kOk:
      break;
    case KeyResult::kNoEffect:
      *no_effect = true;
      *no_effect_reason = NoEffect::kCulled;
      return Skip::kCount;
    case KeyResult::kEdramMode:
      *detail = std::format("mode {}", uint32_t(s.mode.edram_mode));
      return Skip::kEdramMode;
    case KeyResult::kColorGap:
      return Skip::kColorGap;
  }
  // The scale of the draw's targets (the last draw's for the same state while
  // no target was made or grown since), and the slope-scaled depth
  // bias in its host pixels: a host pixel is 1/scale of the guest's,
  // so is the depth slope across it -- Xenia multiplies the slope factor by
  // the scale. The constant part is in depth units and stays.
  const bool has_depth = d.key.depth_format != 0;
  DrawTargetScale target_scale;
  if (target_sig_) {
    if (r.target_size_bits != 0 && edram_->DrawTargetMemoReady()) {
      //
      const uint64_t target_serial = edram_->change_serial();
      bool hit;
      const auto& target = draw_target_memo_.Get(*edram_, s, d.key.color_count, has_depth,
                                                r.target_size_bits, hit);
      ++memo_tries_[size_t(Memo::kTargetSig)];
      memo_hits_[size_t(Memo::kTargetSig)] += hit;
      target_scale = target.scale;
      if (has_depth) {
        d.memo_depth_serial = target_serial;
        d.memo_depth_key = target.depth;
      }
    } else {
      // Let startup discovery and the missing-size diagnostics run normally.
      target_scale = DrawScale(*edram_, s, d.key.color_count, has_depth, r.target_size_bits);
    }
  } else if (state_same && memo.draw_scale_valid &&
             memo.draw_scale_serial == edram_->change_serial() &&
             memo.draw_scale_colors == d.key.color_count &&
             memo.draw_scale_depth_format == uint32_t(d.key.depth_format)) {
    target_scale = memo.draw_scale;
  } else {
    target_scale = DrawScale(*edram_, s, d.key.color_count, has_depth, r.target_size_bits);
    memo.draw_scale_valid = true;
    memo.draw_scale_serial = edram_->change_serial();
    memo.draw_scale_colors = d.key.color_count;
    memo.draw_scale_depth_format = uint32_t(d.key.depth_format);
    memo.draw_scale = target_scale;
  }
  const Scale scale = target_scale.scale;
  const bool mirror_redirect = mirror_view_ && mirror_view_->redirecting();
  // CHECK: the single-sample mirror draw and clear must agree on both APIs
  // when the main target uses MSAA.
  const uint32_t host_samples = mirror_redirect ? 1u : target_scale.host_samples;
  inputs.msaa_guest_samples = mirror_redirect ? 0u : target_scale.msaa_guest;  // Pipelines::Get remembers the pipeline for a level change
  d.scale = scale;
  d.scene = target_scale.scene;
  // The pipeline rasterizes at the targets' host samples.
  d.key.sample_count = host_samples;
  // The memo above keeps the packed word. The draw target supplies the actual scale.
  // CHECK: at 1x compare the two bloom paths bit for bit on both APIs.
  d.key.ps_variant = variant_wait::BloomWord(d.key.ps_variant, scale.unit(), skip_identity_bloom_);
  const bool cutout_tests = ComputeAlphaTest(s).discard;
  const bool cutout_coverage = s.color_control.alpha_to_mask_enable;
  bool cutout_colour = false;
  if (cutout_tests || cutout_coverage) {
    for (uint32_t i = 0; i < d.key.color_count; ++i) {
      cutout_colour |= UnpackBlend(d.key.blend[i]).renderTargetWriteMask != 0;
    }
    const bool cuts = larecomp::shaderpack::chain::SpecOf(d.key.ps_variant) != 0;
    cutout_counts_.Add(cutout_tests, cutout_coverage, cuts, cutout_colour);
    const xreg::RB_DEPTHCONTROL dc = s.depth_control;
    const bool main_depth = s.depth_bound && temporal::MainDepthSamples(DepthEdramKey(s)) != 0;
    const bool blended = d.key.color_count != 0 && UnpackBlend(d.key.blend[0]).blendEnabled;
    const bool depth_tested = s.depth_bound && dc.z_enable;
    compat::CutoutClass c;
    c.targets = uint8_t(d.key.color_count);
    c.mask = d.key.color_count != 0 ? uint8_t(UnpackBlend(d.key.blend[0]).renderTargetWriteMask) : uint8_t(0);
    c.depth_func = uint8_t(dc.zfunc);
    c.clears = uint8_t((std::min)(main_colour_clears_, 3u));
    c.main_depth = main_depth;
    c.depth_tested = depth_tested;
    c.depth_write = depth_tested && dc.z_write_enable;
    c.stencil = s.depth_bound && dc.stencil_enable;
    c.blended = blended;
    c.tested = cutout_tests;
    c.to_coverage = cutout_coverage;
    c.dithered = s.color_control.alpha_to_mask_offset0 != s.color_control.alpha_to_mask_offset1;
    c.cuts = cuts;
    c.collector = d.ps && (d.ps->features & ShaderStore::FeatureBit(larecomp::shaderpack::kFeatureShadowFilter)) != 0;
    if (d.key.color_count != 0) {
      const EdramKey color = ColorEdramKey(s, 0);
      c.main_colour = temporal::MainColorSamples(color) != 0;
      c.format = color.format;
    }
    const compat::CutoutPass pass = compat::ClassifyCutout(main_depth, cutout_colour, c.main_colour, c.collector);
    const compat::CutoutAction act = compat::ActOnCutout(cutout_leave_out_, cutout_late_depth_, pass, depth_tested,
                                                         blended, c.stencil, cutout_depth_owed_);
    cutout_passes_.Add(c, act);
    if (pass == compat::CutoutPass::kPrePass || pass == compat::CutoutPass::kPrePassColour) {
      cutout_depth_owed_ |= act.depth_off || act.leave_out || act.clear_after;
      cutout_clear_due_ |= act.clear_after;
    }
    if (act.leave_out) {
      *no_effect = true;
      *no_effect_reason = NoEffect::kCulled;
      return Skip::kCount;
    }
    // The key is what is drawn with, the state what the EDRAM tracking reads.
    if (act.depth_off) {
      d.key.depth &= ~2u;  // depth write (pipelines.cpp)
      d.state.depth_control.z_write_enable = 0;
    } else if (act.depth_on) {
      d.key.depth |= 2u;
      d.state.depth_control.z_write_enable = 1;
    }
  }
  // The UI layer split (frame_layers.h): a draw into the UI target after the composite marker
  // gets the alpha blend that collects coverage, in the key only (the memo above keeps the game's).
  if (layers_ && layers_->ui_phase() && d.key.color_count != 0) {
    d.ui_layer = layers_->ClassifyDraw(ColorEdramKey(s, 0), host_samples, r.ps_identity, d.key);
  }
  // The UI sharpening (ui_sharp.h): a UI draw (after the composite marker, into one of the menus' render-to-texture views, or an inline
  // draw of a frame that has no scene) that magnifies the console's bitmaps through a bilinear fetch takes the variant of its pixel
  // shader that reconstructs them sharper (and the census, when asked for, notes what it reads). In the key only: the memo keeps the
  // game's, as for the layer split above.
  if ((ui_phase_ || r.kind == DrawKind::kInline) && d.key.color_count != 0 && d.ps) {
    if (const uint32_t variant = UiSharpDraw(view, s, d, scale)) {
      d.key.ps_variant = variant;
    }
  }
  if (!scale.unit() && d.bias.slope != 0.0f && scale_depth_bias_) {
    d.bias.slope *= scale.value();
    if (!pipelines_->dynamic_depth_bias()) {
      d.key.slope_scaled_depth_bias = d.bias.slope;
    }
  }
  // The G-buffer (gbuffer.h): a main view draw in the frame's window whose pixel shader has the variant takes it and carries the sidecar as a second colour
  // target, which it writes. In the pipeline's key only (d.key stays the guest's, as for the UI sharpening above).
  // A draw of the rear view mirror's phase that redirects (mirror_view.h) goes into a framebuffer of one colour and a depth: no planes, and none of the second draws below.
  if (gbuffer_ && !gbuffer_->active() && !mirror_redirect && gbuffer_->tracks_pause_fx() && d.key.color_count != 0) {
    const uint32_t samples = temporal::MainColorSamples(ColorEdramKey(s, 0));
    if (samples != 0) gbuffer_->NoteDraw(gbuffer::Why::kWindowClosed, r.ps_identity, samples);
  }
  PipelineKey pipeline_key = (gbuffer_ && gbuffer_->active() && !mirror_redirect) ? GBufferKey(s, r, d) : d.key;  // not const: the headlight's pending-pipeline fallback below drops its feature from it
  namespace chain = larecomp::shaderpack::chain;
  namespace sp = larecomp::shaderpack;
  namespace tone = hdr_tonemap_rules;
  // Choose from the live setting here, after the key memo: the memo can hold
  // a word selected before the setting changed. Both pipelines must be ready
  // before changing either draw; a pending switch keeps the old blocks too.
  const uint32_t tone_word = chain::SoloWord(sp::kFeatureToneCurve);
  static_assert(tone::kNormalToneMap == temporal::kToneMapPs);
  const size_t tone_view = d.ps ? tone::ToneViewIndex(d.ps->key) : tone::kToneViewCount;
  if (tone_view < tone_switch_.size() && !d.ps->HasWord(tone_word) &&
      tone::CurrentToneCurve() != tone::ToneCurve::kGame) ++tone_switch_[tone_view].fallbacks;
  const bool tone_controlled = tone_view < tone_switch_.size() && d.ps->HasWord(tone_word) &&
      chain::SpecOf(pipeline_key.ps_variant) == 0 && !d.gbuffer_attached && !mirror_redirect;
  if (tone_view < tone_switch_.size()) {
    pipeline_key.ps_variant = variant_wait::ToneCurveDrawWord(
        pipeline_key.ps_variant, tone_controlled, [&](uint32_t word) { return d.ps->HasWord(word); });
  }
  if (tone_controlled) {
    auto& tone_switch = tone_switch_[tone_view];
    tone_switch.requested = tone::CurrentToneCurve();
    const bool changed = tone_switch.requested != tone_switch.current;
    const bool want_float = hdr_tone_ && hdr_tone_->FloatSceneLikely(
        temporal_ && temporal_->HoldsAaOff(false));
    tone::ToneCurveConstants guest{}, hdr{};
    double grey = 0.0;
    bool calibrated = tone_switch.requested == tone::ToneCurve::kGame;
    if (!calibrated) {
      tone::ToneDrawParameters parameters{};
      calibrated = tone::ToneDrawParametersFromBank(d.ps->tone_registers, banks.ps, &parameters) &&
          tone::GameCurveMidGrey(parameters.white_squared, &grey, parameters.brightness) &&
          tone::MakeToneCurveConstants(tone_switch.requested, parameters.white_squared, 1.0, 100.0, &guest, parameters.brightness);
      if (calibrated) {
        hdr = guest;
        if (want_float) {
          calibrated = tone::MakeToneCurveConstants(tone_switch.requested, parameters.white_squared,
              hdr_tone_->PeakInGameUnits(parameters.gamma), hdr_tone_->paper_white(), &hdr, parameters.brightness);
        }
      }
    }
    bool guest_ready = calibrated, float_ready = calibrated;
    if (changed && calibrated) {
      PipelineKey desired = pipeline_key;
      desired.ps_variant = tone_switch.requested == tone::ToneCurve::kGame ? 0 : tone_word;
      const Deferral waits{&Scene::AlwaysMaySkip, nullptr, sync_builds::Kind::kGuestDraw, true};
      bool pending = false;
      guest_ready = pipelines_->Get(desired, inputs, &waits, &pending) != nullptr;
      if (want_float) {
        PipelineKey float_key;
        hdr_tone_->VariantKey(HdrToneMap::Action::kToneMap, desired, &float_key);
        const auto* variant = shaders_.FindHdrVariant(d.ps->key);
        float_ready = variant && variant->DrawnWith(d.vs->key) && d.ps->HasWord(float_key.ps_variant);
        if (float_ready) {
          const Deferral float_waits{&Scene::AlwaysMaySkip, nullptr, sync_builds::Kind::kHdrVariant, true};
          pending = false;
          float_ready = pipelines_->Get(float_key, inputs, &float_waits, &pending) != nullptr;
        }
      }
    }
    const auto switched = variant_wait::ApplyToneCurveSwitch(tone_switch, calibrated, guest_ready, want_float, float_ready, guest, hdr);
    variant_wait::ApplyToneCurveGrey(tone_switch, switched, calibrated, float(grey));
    pipeline_key.ps_variant = tone_switch.current == tone::ToneCurve::kGame ? 0 : tone_word;
    d.tone_constants = tone_switch.guest;
    d.hdr_tone_constants = tone_switch.hdr;
  }
  constexpr uint32_t glow_feature = larecomp::shaderpack::kFeatureGlowNeutral;
  if (d.ps && (d.ps->features & chain::FeatureBit(glow_feature)) &&
      larecomp::settings::mcla_gpu_glow_neutral.Get() && d.key.color_count != 0 &&
      !d.gbuffer_attached && !mirror_redirect && !chain::IsPacked(pipeline_key.ps_variant) &&
      std::has_single_bit(d.ps->texture_fetch_mask) &&
      side_views::Classify(ColorEdramKey(s, 0), r.target_size_bits) == SideView::kReflection) {
    const uint32_t word = chain::Word(chain::FeatureBit(glow_feature), chain::SpecOf(pipeline_key.ps_variant));
    if (d.ps->HasWord(word)) {
      uint32_t dwords[6];
      view.FetchGroup(uint32_t(std::countr_zero(d.ps->texture_fetch_mask)), dwords);
      xe::TextureFetch fetch;
      std::memcpy(&fetch, dwords, sizeof(fetch));
      //
      if (fetch.type == xe::FetchConstantType::kTexture && fetch.format == xe::TextureFormat::k_DXT1) {
        pipeline_key.ps_variant = word;
      }
    }
  }
  // The far city's mirror image on the water: a vertex with no reflection height in its colour gets no position (shaderpack/variants/reflect_marker.h).
  constexpr uint32_t marker_feature = larecomp::shaderpack::kFeatureReflectMarker;
  if (d.vs && (d.vs->features & chain::FeatureBit(marker_feature))) {
    pipeline_key.vs_variant = variant_wait::ReflectMarkerDrawWord(pipeline_key.vs_variant, larecomp::settings::mcla_gpu_reflection_marker.Get(),
                                                                  [&](uint32_t word) { return d.vs->HasWord(word); });
  }
  // The per-texture material row (gbuffer_materials.h) of the texture the draw's pixel shader takes its colour from (the material table's diffuse slot: slot 0 for almost every shader, the
  // windows', tiles' and metal props' second), looked up once per draw that writes the planes (a cache hit; empty at no cost unless a table file exists or the census is on).
  // CHECK: not compiled with the rest of Scene (no build in this package).
  d.gbuffer_texture = {};
  if (d.gbuffer_attached && d.gbuffer_variant != 0 && d.ps && textures_) {
    gbuffer_materials_.EnsureLoaded(shaders_.folder());
    const uint32_t diffuse_slot = gbuffer_materials_.DiffuseSlotOf(d.ps->key);
    if (diffuse_slot < 32 && (d.ps->texture_fetch_mask & (1u << diffuse_slot)) != 0) {
      uint32_t diffuse_dwords[6];
      view.FetchGroup(diffuse_slot, diffuse_dwords);
      const TextureFetch diffuse = ReadTextureFetch(diffuse_dwords);
      if (diffuse.is_texture) {
        d.gbuffer_texture = gbuffer_texmat_.Resolve(*textures_, shaders_.folder(), diffuse.key, frame_serial_);
      }
    }
  }
  // The last draw's pipeline when the key repeats; the key names the
  // shaders, their variants and the input layout.
  ++memo_tries_[size_t(Memo::kPipeline)];
  if (pipeline_memo_ && pipeline_key == pipeline_memo_key_) {
    ++memo_hits_[size_t(Memo::kPipeline)];
    d.pipeline = pipeline_memo_;
  } else {
    // A miss may leave the draw out while a builder thread makes the pipeline (not while a capture
    // runs: sync_builds.h).
    const SkipAsk ask{this, &d};
    const Deferral deferral{&Scene::MaySkipForPipeline, &ask};
    // The pipelines the stack adds to a draw (the headlight's word, the G-buffer's planes) are the game's own plus an extra, and the game's own pipeline is the fallback: such a draw
    // waits for its pipeline whatever the game's rule says (the lit world draws all write the stencil, which the rule refuses), and goes on without the extra meanwhile, so the render
    // thread never makes them (variant_wait.h: the ladder of keys below). Only the game's own key at the end of the ladder keeps the game's rule. A take still waits (sync_builds.h).
    // A variant whose build FAILS takes the same way down, for good (the failed key is remembered: pipelines.h, Deferral::has_fallback); only the game's own key failing drops the draw.
    const Deferral waits{&Scene::AlwaysMaySkip, nullptr, sync_builds::Kind::kGuestDraw, true};
    ReadyFallback ui_fallback;
    const Deferral ui_deferral{nullptr, nullptr, sync_builds::Kind::kGuestDraw, false, &ui_fallback};
    const auto extras_of = [&](const PipelineKey& key) {
      return variant_wait::Extras{d.gbuffer_attached, variant_wait::HasHeadlight(key.ps_variant),
                                  variant_wait::RoadFeature(key.ps_variant) != chain::kNoFeature};
    };
    const auto ask_for = [&](const PipelineKey& key) -> const Deferral* {
      if (variant_wait::CanUseUiSharpFallback(key.ps_variant, d.gbuffer_attached) &&
          larecomp::settings::mcla_gpu_ui_sharp_background.Get()) {
        ui_fallback.key = key;
        ui_fallback.key.ps_variant = chain::SpecOf(key.ps_variant);
        return &ui_deferral;
      }
      // The reflection's vertex variant has the game's own pipeline to fall back to (below).
      if (chain::HasFeature(key.vs_variant, marker_feature)) {
        return &waits;
      }
      return variant_wait::AskFor(extras_of(key)) == variant_wait::Ask::kAlways ? &waits : &deferral;
    };
    // What the lookup just made says to do (variant_wait::NextStep): no pipeline, being made or failed, and a key with a fallback.
    bool pending = false;
    const auto falls_back = [&]() { return variant_wait::NextStep(extras_of(pipeline_key), d.pipeline != nullptr, pending) == variant_wait::Next::kFallBack; };
    d.pipeline = pipelines_->Get(pipeline_key, inputs, ask_for(pipeline_key), &pending);
    if (falls_back() && d.gbuffer_attached) {
      // The pipeline with the G-buffer's planes is being made in the background (the first frames with the sidecar on: every pipeline of the main view's window is a new
      // key when the non writers carry it), or its build failed (not pending: it never will be there): this draw is the game's own, with no planes, instead of being left out
      // of the frame; while it is being made the key stays asked for and the next frame that has it takes it. The planes keep what the frame wrote there (a hole the
      // consumers read as no data or an earlier surface) for these few frames, or for good when the build failed.
      if (!pending) {
        pipelines_->NoteVariantFailedDraw();
      }
      pipeline_key = d.key;
      d.gbuffer_attached = false;
      d.gbuffer_variant = 0;
      d.gbuffer_planes = 0;
      d.gbuffer_mode = gbuffer::PlaneMode::kNone;
      d.gbuffer_zero_planes = false;
      pending = false;
      gbuffer_->NoteFallbackDraw();
      d.pipeline = pipelines_->Get(pipeline_key, inputs, ask_for(pipeline_key), &pending);
    }
    const uint32_t road_feature = variant_wait::RoadFeature(pipeline_key.ps_variant);
    if (falls_back() && road_feature != chain::kNoFeature) {
      // Keep the road or its reflected glow visible while the variant builds or if it fails.
      if (!pending) {
        pipelines_->NoteVariantFailedDraw();
      }
      pipeline_key.ps_variant = variant_wait::WordWithoutFeature(pipeline_key.ps_variant, road_feature,
                                                                [&](uint32_t rest) { return d.ps && d.ps->HasWord(rest); });
      pending = false;
      d.pipeline = pipelines_->Get(pipeline_key, inputs, ask_for(pipeline_key), &pending);
    }
    if (falls_back() && variant_wait::HasHeadlight(pipeline_key.ps_variant)) {
      // The headlight variant's pipeline is being made in the background (the first night, or the first time the setting is on), or its build failed (not pending): this
      // draw is the same shader without the headlight (the other features of a composed word stay when the pack has that word, else the game's own shader), instead of
      // being left out of the frame; while it is being made the key stays asked for and the next frame that has it takes it, when the build failed the key stays out for
      // good. It is the pipeline's key that changes. The sidecar's planes are already gone here: the planes' rung above comes first and takes the draw to the guest's own
      // key (d.key) whenever the draw carries them.
      const uint32_t word = variant_wait::WordWithoutHeadlight(pipeline_key.ps_variant, [&](uint32_t rest) { return d.ps && d.ps->HasWord(rest); });
      pipeline_key.ps_variant = word;
      if (!pending) {
        pipelines_->NoteVariantFailedDraw();
      }
      pending = false;
      if (headlights_) {
        headlights_->NoteFallbackDraw();
      }
      d.pipeline = pipelines_->Get(pipeline_key, inputs, ask_for(pipeline_key), &pending);
    }
    if (!d.pipeline && chain::HasFeature(pipeline_key.vs_variant, marker_feature)) {
      // Being made in the background, or its build failed: the game's own vertex shader draws meanwhile.
      if (!pending) {
        pipelines_->NoteVariantFailedDraw();
      }
      pipeline_key.vs_variant = chain::SpecOf(pipeline_key.vs_variant);
      pending = false;
      d.pipeline = pipelines_->Get(pipeline_key, inputs, ask_for(pipeline_key), &pending);
    }
    if (ui_fallback.used) {
      // CHECK: on D3D12 and Vulkan, compare consecutive cold UI frames as the
      // sharpening takes over. The same draw still writes colour and stencil.
      // Leave the original key out of the memo so the next frame can take it.
      pipeline_key = ui_fallback.key;
    } else if (d.pipeline) {
      pipeline_memo_key_ = pipeline_key;
      pipeline_memo_ = d.pipeline;
    } else if (pending) {
      // Not memoized: the next draw with the key asks again, and takes the
      // pipeline once it is ready. (Only the game's own key is left here: variant_wait::Next::kWait.)
      pipelines_->NoteSkippedDraw(pipeline_key);
      NoteTargetsDrawn(d);
      return Skip::kPipelinePending;
    }
  }
  if (!d.pipeline) {
    // The game's own key failed (variant_wait::Next::kDrop: a key with an extra never gets here, it took the rung below): nothing is left to draw this draw with.
    *detail = std::format("VS {:016X} PS {:016X}", d.key.vs, d.key.ps);
    return Skip::kPipeline;
  }
  if (!glow_neutral_logged_ && chain::HasFeature(pipeline_key.ps_variant, glow_feature)) {
    glow_neutral_logged_ = true;
    REXLOG_INFO("[gpu] reflected lamp glow: using BC1 chroma correction (PS {:016X}, variant {:#x})", d.key.ps, pipeline_key.ps_variant);
  }
  if (!reflect_marker_logged_ && chain::HasFeature(pipeline_key.vs_variant, marker_feature)) {
    reflect_marker_logged_ = true;
    REXLOG_INFO("[gpu] water reflection: vertices with no reflection height are left out (VS {:016X}, variant {:#x})", d.key.vs, pipeline_key.vs_variant);
  }
  Lap(Stage::kPipeline);

  // Viewport and constants.
  const bool ps_writes_depth = d.ps && (d.ps->ps_outputs & ShaderStore::kOutputDepth) != 0;
  SharedConstants shared;
  uint32_t issues = 0;
  if (state_same && memo.constants_valid && memo.ps_writes_depth == ps_writes_depth &&
      memo.scale == scale && memo.samples == host_samples) {
    d.viewport = memo.viewport;
    shared = memo.shared;
  } else {
    // At the scale of the draw's targets (DrawScale above).
    d.viewport = ComputeViewport(s, ps_writes_depth, scale);
    shared = base_shared_;
    issues = FillSharedConstants(s, d.viewport, host_samples, shared);
    // The pixel position a pixel shader receives, in guest pixels (v7).
    shared.inv_resolution_scale[0] = 1.0f / scale.value();
    shared.inv_resolution_scale[1] = 1.0f / scale.value();
    memo.constants_valid = true;
    memo.ps_writes_depth = ps_writes_depth;
    memo.scale = scale;
    memo.samples = host_samples;
    memo.viewport = d.viewport;
    memo.shared = shared;
  }
  // After the memo: the primitive is the draw's, not the state's.
  if (d.primitive.conversion == PrimitiveConversion::kRectList) {
    NudgeRectangle(s, scale, d.viewport);
    shared.pos_offset[0] = d.viewport.ndc_offset[0];
    shared.pos_offset[1] = d.viewport.ndc_offset[1];
  }
  // A large guest depth offset moves the near end of the draw's depth range (depth_offset_rules.h). After the memo: it is the draw's, not the viewport's.
  // A shader that writes its depth never had the offset (a depth bias moves the interpolated depth alone), and the range would clamp what it writes.
  d.world_min_depth = d.viewport.viewport.minDepth;
  if (d.bias.range_shift != 0.0f && !ps_writes_depth) {
    d.viewport.viewport.minDepth = depth_offset::ShiftedMinDepth(d.viewport.viewport.minDepth, d.viewport.viewport.maxDepth, d.bias.range_shift);
  }
  if (issues & ~constants_issues_reported_) {
    const uint32_t fresh = issues & ~constants_issues_reported_;
    constants_issues_reported_ |= issues;
    if (fresh & kIssueMinMaxWithExpBias) {
      REXLOG_ERROR("[gpu] scene: a MIN/MAX blend with a source factor on RT0 together with an "
                   "exponent bias; one premult mode cannot carry both (the bias is applied) "
                   "(reported once)");
    }
    if (fresh & kIssueExpBiasBeyondRt0) {
      REXLOG_ERROR("[gpu] scene: an exponent bias on RT1-3; only RT0's reaches the shader "
                   "(reported once)");
    }
  }
  if (temporal_ && temporal_->active()) {
    temporal_->BeforeTextures(r);  // the anchor draw's textures are bound without the stand-in
  }
  // Ultrawide: the UI of a widened picture is drawn squeezed, in the middle (UiSqueezeOf). After the
  // memo above, which keeps the game's own position.
  d.ui_squeeze = UiSqueezeOf(view, s, d.key, d.input_layout, d.primitive.conversion, &d.ui_clip);
  d.ui_hidden = ui_hide_draw_;
  d.ui_vertical = ui_vertical_;
  d.ui_screen_height = ui_screen_height_;
  d.ui_shift = UiShiftOf(d.ui_clip);
  if (d.ui_squeeze < 1.0f || d.ui_shift != 0.0f) {
    if (d.ui_vertical) {
      SqueezeSharedY(shared, d.viewport.viewport, scale.Edge(d.ui_screen_height), d.ui_squeeze,
                     d.ui_shift);
    } else {
      SqueezeSharedX(shared, d.viewport.viewport, scale.Edge(s.surface_pitch), d.ui_squeeze,
                     d.ui_shift);
    }
  }
  Lap(Stage::kConstants);
  // HDR stage 3: the tone map, and what the game draws into its target before the marker, are drawn
  // again into the float scene image (hdr_tonemap.h).
  if (hdr_tone_ && hdr_tone_->active() && d.key.color_count != 0 && !mirror_redirect && hdr_tone_->Wants(d.ps)) {
    // Classify and build the float pipeline from the curve actually drawn.
    // Keep the original guest key for the rest of the draw's bookkeeping.
    const uint32_t guest_word = d.key.ps_variant;
    d.key.ps_variant = hdr_tonemap_rules::DrawnToneMapWord(guest_word, pipeline_key.ps_variant);
    PrepareHdrDraw(d, inputs, banks, host_samples);
    d.key.ps_variant = guest_word;
  }
  // A car's shadow decal, a particle, a light volume or a piece of glass is drawn again into the
  // coverage image of the mask the upscaler takes (upscaler_masks.h).
  if (d.key.color_count == 1 && !mirror_redirect && UpscalerRunning() && larecomp::settings::mcla_gpu_upscaler_masks.Get()) {
    const UpscalerMasks::Kind kind = UpscalerMasks::KindOf(r.vs_identity, r.ps_identity);
    if (kind != UpscalerMasks::Kind::kNone) {
      PrepareUpscalerMask(d, inputs, kind);
    }
  }
  const uint32_t ps_fetch_mask = d.ps ? d.ps->texture_fetch_mask : 0u;
  const uint32_t fetch_mask = d.vs->texture_fetch_mask | ps_fetch_mask;
  uint32_t surface_fetch_mask = 0;
  if (ps_fetch_mask && d.key.color_count != 0) {
    const bool ui = (!mirror_redirect && UiSharpContext(view, s) != ui_sharp::Context::kNone) ||
                    side_views::Classify(ColorEdramKey(s, 0), r.target_size_bits) == SideView::kUiMap;
    const bool post = aniso::IsPostPixelShader(r.ps_identity) || r.ps_identity == temporal::kToneMapPs;
    surface_fetch_mask = aniso::SurfaceFetchMask(ps_fetch_mask, edram_->scene_phase() || mirror_redirect, ui, post);
  }
  FillTextureTables(view, fetch_mask, surface_fetch_mask, scale, shared, d.scene ? SceneBias() : 0);
  if (larecomp::vinyl_trace::Enabled() && s.color[0].bound &&
      (s.surface_pitch == 1040 || s.surface_pitch == 1024)) {
    std::string fetches;
    for (uint32_t mask = fetch_mask; mask != 0; mask &= mask - 1) {
      const uint32_t slot = uint32_t(std::countr_zero(mask));
      uint32_t words[6];
      view.FetchGroup(slot, words);
      const TextureFetch fetch = ReadTextureFetch(words);
      if (!fetch.is_texture) continue;
      std::string copy = "guest";
      const ResolveCache::Product* product = resolve_ ? resolve_->Find(fetch.key, fetch.image_base_page) : nullptr;
      if (product) {
        uint32_t cov = 0, cells = 0;
        if (!product->coverage.empty()) {
          cov = product->coverage[0].covered;
          cells = product->coverage[0].cells_x * product->coverage[0].cells_y;
        }
        copy = std::format("product(w={},cov={}/{},ly={},lf={},act={})", product->writes,
                           cov, cells, uint32_t(product->layout), product->last_frame,
                           product->active);
      } else if (slot < last_fetch_.size() && last_fetch_[slot] && last_fetch_[slot]->from_product) {
        copy = "resolve-memory";
      }
      fetches += std::format(" s{}={} [{}]", slot, fetch.key.Describe(), copy);
    }
    std::string bounds;
    if (r.kind == DrawKind::kInline && d.input_layout && !d.input_layout->streams.empty() &&
        r.inline_stride != 0 && r.count >= 3 && r.count <= 6 &&
        r.inline_bytes >= r.count * r.inline_stride) {
      const int32_t offset = d.input_layout->streams[0].position_offset;
      if (offset >= 0 && uint32_t(offset) + 8 <= r.inline_stride) {
        float lo_x = 0, hi_x = 0, lo_y = 0, hi_y = 0;
        bool first = true;
        const uint8_t* data = view.inline_data();
        for (uint32_t v = 0; v < r.count; ++v) {
          const uint8_t* at = data + size_t(v) * r.inline_stride + uint32_t(offset);
          const uint32_t bx = LoadBe32(at), by = LoadBe32(at + 4);
          float x, y;
          std::memcpy(&x, &bx, 4);
          std::memcpy(&y, &by, 4);
          if (!std::isfinite(x) || !std::isfinite(y)) continue;
          if (first) {
            lo_x = hi_x = x;
            lo_y = hi_y = y;
            first = false;
          } else {
            lo_x = std::min(lo_x, x);
            hi_x = std::max(hi_x, x);
            lo_y = std::min(lo_y, y);
            hi_y = std::max(hi_y, y);
          }
        }
        if (!first) bounds = std::format(" inline=({:.1f},{:.1f})-({:.1f},{:.1f})", lo_x, lo_y, hi_x, hi_y);
      }
    }
    const EdramKey color_key = ColorEdramKey(s, 0);
    const uint32_t vte_flags =
        (s.vte.vport_x_scale_ena ? 1u : 0u) | (s.vte.vport_x_offset_ena ? 2u : 0u) |
        (s.vte.vport_y_scale_ena ? 4u : 0u) | (s.vte.vport_y_offset_ena ? 8u : 0u) |
        (s.vte.vport_z_scale_ena ? 16u : 0u) | (s.vte.vport_z_offset_ena ? 32u : 0u);
    uint64_t vhash = 1469598103934665603ull, phash = 1469598103934665603ull;
    for (uint8_t byte : banks.vs) {
      vhash = (vhash ^ byte) * 1099511628211ull;
    }
    for (uint8_t byte : banks.ps) {
      phash = (phash ^ byte) * 1099511628211ull;
    }
    uint64_t ihash = 1469598103934665603ull;
    if (r.kind == DrawKind::kInline && view.inline_data() && r.inline_bytes) {
      for (uint32_t i = 0; i < r.inline_bytes; ++i) {
        ihash = (ihash ^ view.inline_data()[i]) * 1099511628211ull;
      }
    }
    std::string vs_blocks;
    for (uint32_t k = 0; k < r.vs_delta_count && k < 8; ++k) {
      vs_blocks += std::format("{} ", view.vs_block_indices()[k]);
    }
    std::string bank_dump;
    {
      static uint32_t full_dump_count = 0, partial_dump_count = 0;
      const uint32_t gf = larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed);
      const bool is_vinyl_2d = r.vs_identity == 0xf8b6972a1d56b354ull ||
                               r.vs_identity == 0xa900ca6be378e844ull;
      bool dump = false;
      if (is_vinyl_2d) {
        if (gf >= 15000 && gf < 22000) {
          if (full_dump_count < 500) {
            dump = true;
            ++full_dump_count;
          }
        } else if (gf >= 22000 && partial_dump_count < 80) {
          dump = true;
          ++partial_dump_count;
        }
      }
      if (dump) {
        static constexpr char kHex[] = "0123456789abcdef";
        bank_dump.resize((banks.vs.size() + banks.ps.size()) * 2 + 1);
        size_t at = 0;
        for (uint8_t byte : banks.vs) {
          bank_dump[at++] = kHex[byte >> 4];
          bank_dump[at++] = kHex[byte & 15];
        }
        bank_dump[at++] = '|';
        for (uint8_t byte : banks.ps) {
          bank_dump[at++] = kHex[byte >> 4];
          bank_dump[at++] = kHex[byte & 15];
        }
        bank_dump.resize(at);
      }
    }
    std::string decl;
    std::string vsregs;
    if (r.kind == DrawKind::kInline && bounds.find("1023.5") != std::string::npos) {
      for (uint32_t k = 0; k < r.decl_count; ++k) {
        const nfx::DeclarationElement e = nfx::ReadDeclarationElement(view.decl_records(), k);
        if (e.stream == 0xFF) break;
        decl += std::format(" {}/{}:{}:u{}:{}", e.stream, e.offset, e.type, e.usage,
                            e.usage_index);
      }
      decl += " verts=[";
      if (r.inline_stride == 36 && r.inline_bytes >= 108) {
        const uint8_t* data = view.inline_data();
        for (uint32_t v = 0; v < 3; ++v) {
          const uint8_t* at = data + size_t(v) * r.inline_stride;
          float f[6], uv[2];
          uint32_t color;
          std::memcpy(f, at, 24);
          std::memcpy(&color, at + 24, 4);
          std::memcpy(uv, at + 28, 8);
          decl += std::format("{}(pos{:.2f},{:.2f},{:.2f} n{:.2f},{:.2f},{:.2f} c{:08x} uv{:.3f},{:.3f}) ",
                              v, f[0], f[1], f[2], f[3], f[4], f[5], color, uv[0], uv[1]);
        }
      }
      decl += "]";
      if (r.ps_identity == 0x5ca2eecd341441ffull) {
        for (uint32_t i = 0; i < 32; ++i) {
          const uint32_t bits = LoadBe32(banks.vs.data() + 4 * i);
          float value;
          std::memcpy(&value, &bits, 4);
          vsregs += std::format("{:.4g},", value);
        }
      }
    }
    REXLOG_INFO(
        "[vinyl-gpu] fs={} gf={} t={} draw-prep target={} pitch={} target_bits={:#x} kind={} "
        "prim={} count={} vs={:016x} ps={:016x} viewport=({:.1f},{:.1f},{:.1f},{:.1f}) "
        "blend={:#x} raster={:#x} depth={:#x} totop={} pix={} aen={} af={} a2m={} "
        "vtectl={:#x} cmask={:#x} topo={}{}{} vh={:016x} ph={:016x} vsd={} psd={} vsb=[{}] "
        "ih={:016x} istride={} vsregs=[{}] bank=[{}] fetches=[{}]",
        frame_serial_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
        larecomp::vinyl_trace::NowMs(), DescribeEdramKey(color_key), color_key.pitch,
        r.target_size_bits, uint32_t(r.kind), uint32_t(r.primitive), r.count, r.vs_identity,
        r.ps_identity, d.viewport.viewport.x, d.viewport.viewport.y, d.viewport.viewport.width,
        d.viewport.viewport.height, d.key.blend[0], d.key.raster, d.key.depth,
        (d.key.blend[0] & 0xFu) ? 1u : 0u, uint32_t(s.vtx.pix_center),
        s.color_control.alpha_test_enable ? 1 : 0, uint32_t(s.color_control.alpha_func),
        s.color_control.alpha_to_mask_enable ? 1 : 0, vte_flags, s.color[0].write_mask,
        d.key.topology, decl, bounds, vhash, phash, r.vs_delta_count, r.ps_delta_count, vs_blocks,
        ihash, r.inline_stride, vsregs, bank_dump, fetches);
  }
  shared.reserved_v7[0] = 0.0f;
  if (d.ps && (d.ps->flags & larecomp::shaderpack::kFlagPuddleMask) && (ps_fetch_mask & (1u << 3))) {
    const auto puddle_start = Clock::now();
    if (!last_fetch_[3] || !last_fetch_[3]->is_texture) {
      textures_->NotePuddleFallback(puddle_mask::Fallback::kUnavailable);
    } else if (last_fetch_[3]->from_product) {
      textures_->NotePuddleFallback(puddle_mask::Fallback::kResolve);
    } else {
      uint32_t words[6];
      view.FetchGroup(3, words);
      shared.reserved_v7[0] = textures_->PuddleMask(ReadTextureFetch(words)) ? 1.0f : 0.0f;
    }
    textures_->NotePuddleDraw(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - puddle_start).count()));
  }
  if (title_puddle_capture_ && title_puddle_capture_->Wants(r.ps_identity) && list_ && resolve_ && upload_) {
    if (title_puddle_capture_->NeedsUpload()) BindFramebuffer(list_, nullptr);
    title_puddle_capture_->Record(*list_, *resolve_, *upload_, slot_, view,
                                  d.vs->texture_fetch_mask, ps_fetch_mask, shared);
  }
  Lap(Stage::kTextures);
  if (const uint32_t ids = temporal::StencilIdsWritten(d.state) & ~1u;  // a vehicle's part, and where it stands
      ids && paused_blur::Collects(paused_blur::Keeps(larecomp::settings::mcla_gpu_pause_car_blur_keep.Get(),
                                                      larecomp::settings::disable_motion_blur.Get()),
                                   larecomp::settings::mcla_gpu_motion_blur_log.Get())) {
    // The main view's only: a side pass (a mirror, a reflection) writes the same IDs at other places, on some frames.
    bool main_view = !larecomp::settings::mcla_gpu_pause_car_blur_steady.Get();
    if (!main_view) {
      EdramKey color;
      EdramKey depth;
      if (d.key.color_count != 0) {
        color = ColorEdramKey(d.state, 0);
      }
      if (d.key.depth_format != 0) {
        depth = DepthKey(d);
      }
      main_view = bool(temporal::MatchMainView(d.key.color_count != 0 ? &color : nullptr, d.key.depth_format != 0 ? &depth : nullptr));
    }
    double at[3];
    if (main_view && car_frame_rules::WorldTranslation(banks.vs.data(), at)) {
      paused_blur_.NoteDraw(ids, at);
    }
  }
  if (cutout_colour && uint32_t(d.viewport.viewport.width) * uint32_t(d.viewport.viewport.height) > cutout_width_ * cutout_height_) {
    cutout_width_ = uint32_t(d.viewport.viewport.width);
    cutout_height_ = uint32_t(d.viewport.viewport.height);
  }
  if (cutout_test_ != compat::CutoutTest::kGame && larecomp::shaderpack::chain::SpecOf(d.key.ps_variant) != 0) {
    compat::ApplyCutoutTest(cutout_test_, shared.alpha_threshold, shared.alpha_to_mask);
  }
  if (temporal_ && temporal_->active()) {
    NoteTemporal(view, banks, d, shared);
  }
  if (!UploadConstants(r.device, r.ps_identity, banks, shared, d)) {
    return Skip::kUpload;
  }
  if (r.ps_identity == temporal::kAnchorPs && r.vs_identity == temporal::kAnchorVs) {
    const bool held = still_vehicles_pending_;
    NotePlayMotion(banks);
    paused_blur_written_ = 0;
    NeutralizeAnchorBlur(banks, d);
    if (larecomp::settings::mcla_gpu_motion_blur_log.Get()) {
      LogAnchorBlur(d, held);
      if (held) {  // the parts and their draws, when they change
        if (std::string now = paused_blur_.Describe(); now != paused_blur_log_) {
          paused_blur_log_ = now;
          REXLOG_INFO("[gpu] motion blur parts: frame {}{}", frame_serial_, now);
        }
      }
    }
    paused_blur_.EndFrame();
  }
  // The variant pack's features that read constants after the shared block (the sun shadow collector's soft lookup 16 bytes, the car paint's
  // self-reflection and the chrome's 112, the UI sharpening 16 ...): one span with the shared constants and the blocks, each where the chain
  // puts it for this draw's features (the pipeline's word: the G-buffer's stage is in the pipeline's key only, d.key stays the guest's).
  if (pipeline_key.ps_variant >= ShaderStore::kFirstPackedVariant && !UploadVariantConstants(banks, shared, d, pipeline_key.ps_variant)) {
    return Skip::kUpload;
  }
  if (d.hdr_action == HdrToneMap::Action::kToneMap) {
    const bool tone_curve = chain::HasFeature(pipeline_key.ps_variant, sp::kFeatureToneCurve);
    const uint32_t bytes = kHdrSceneConstantsOffset + sizeof(HdrSceneConstants) +
                           (tone_curve ? sizeof(tone::ToneCurveConstants) : 0);
    const UploadSpan span = upload_->Allocate(
        slot_, bytes, kConstantAlignment);
    if (span) {
      std::memcpy(span.cpu, &shared, sizeof(shared));
      std::memcpy(span.cpu + kHdrSceneConstantsOffset, &hdr_tone_->constants(),
                  sizeof(HdrSceneConstants));
      if (tone_curve) {
        std::memcpy(span.cpu + kHdrSceneConstantsOffset + sizeof(HdrSceneConstants),
                    &d.hdr_tone_constants, sizeof(d.hdr_tone_constants));
      }
      d.hdr_shared = span;
    } else {
      hdr_tone_->Failed(d.hdr_action, HdrToneMap::Cause::kUpload, false, false);
      d.hdr_action = HdrToneMap::Action::kNone;
      d.hdr_pipeline = nullptr;
    }
  }
  if (tone_controlled) PrepareToneCapture(d, inputs, banks, shared, pipeline_key, tone_view);
  Lap(Stage::kUpload);

  ++window_.conversions[size_t(d.primitive.conversion)];
  if (larecomp::shaderpack::chain::SpecOf(d.key.ps_variant) != 0) {  // the alpha test / alpha to coverage variant (the main pack's, or a variant pack twin of it)
    ++window_.alpha_coverage_draws;
    if (ComputeAlphaTest(s).discard) ++window_.alpha_test_draws;
  }
  if (s.clip.clip_disable) ++window_.clip_disabled_draws;
  if (d.bias.constant != 0 || d.bias.slope != 0.0f) ++window_.depth_bias_draws;
  if (s.color_control.alpha_to_mask_enable && d.key.color_count > 0 && d.ps &&
      (d.ps->ps_outputs & ShaderStore::kOutputColor0) != 0) {
    ++window_.alpha_to_mask_draws;
    if (d.key.sample_count == 1) ++window_.alpha_to_mask_1x;
    if (s.color[0].exp_bias != 0) ++window_.alpha_to_mask_biased;
    if (AlphaToMaskOffsetsReplaced(s, d.key.sample_count)) {
      ++window_.alpha_to_mask_replaced;
      const uint32_t offsets = s.color_control.value >> 24;
      const bool solid = d.key.sample_count <= 1;
      uint64_t& logged = alpha_to_mask_replaced_logged_[(offsets >> 6) + (solid ? 4 : 0)];
      if (!(logged & (uint64_t(1) << (offsets & 63)))) {
        logged |= uint64_t(1) << (offsets & 63);
        REXLOG_INFO("[gpu] alpha to mask: the game's offsets {:#04x} ({}, {}, {}, {}) take the "
                    "{} (mcla_gpu_a2c_dither_all, {} sample(s))",
                    offsets, offsets & 3, (offsets >> 2) & 3, (offsets >> 4) & 3, offsets >> 6,
                    solid ? "solid 2, 2, 2, 2" : "dithered 3, 1, 0, 2", d.key.sample_count);
      }
    }
  }
  return Skip::kCount;
}

EdramKey Scene::DepthKey(const PreparedDraw& d) const {
  if (!edram_) {
    return {};
  }
  if (d.memo_depth_serial != 0 && d.memo_depth_serial == edram_->change_serial()) {
    return d.memo_depth_key;
  }
  return DrawDepthKey(*edram_, d.state, d.key.color_count, d.target_size_bits);
}

sync_build_log::Background Scene::MaySkipForPipeline(const void* context) {
  using Background = sync_build_log::Background;
  const auto* ask = static_cast<const SkipAsk*>(context);
  if (!ask || !ask->scene || !ask->draw || !ask->scene->edram_) {
    return Background::kRequired;
  }
  const Scene& scene = *ask->scene;
  const PreparedDraw& d = *ask->draw;
  const XenosState& s = d.state;
  // Multisampled targets only. A target is known by its EDRAM identity (base,
  // pitch, format, samples), and a one-off render to texture (a car's paint and
  // vinyls, made once and kept) could share that identity with a pass drawn
  // every frame; those are single-sampled, while the passes whose misses this
  // is for (the scene, 2x; the sun's shadow map, 4x; the reflections, 4x) are
  // not. A skipped draw into a target that is not redrawn would stay wrong.
  if (MsaaSampleCount(s.msaa) < 2) {
    return Background::kSingleSample;
  }
  // Nor a draw that writes the stencil: later draws in the frame test what it
  // leaves, so without it they go unclipped far beyond the draw itself (the
  // radar's circle: the whole map over the screen for a frame as the map closes).
  if (d.key.depth_format != 0 && s.depth_control.stencil_enable && StencilWrites(s)) {
    return Background::kStencilWrite;
  }
  bool any = false;
  for (uint32_t i = 0; i < d.key.color_count; ++i) {
    if (!scene.edram_->DrawnEveryFrame(ColorEdramKey(s, i), scene.frame_serial_,
                                       kPipelineSkipFrames)) {
      return Background::kTargetHistory;
    }
    any = true;
  }
  if (d.key.depth_format != 0) {
    if (!scene.edram_->DrawnEveryFrame(scene.DepthKey(d), scene.frame_serial_, kPipelineSkipFrames)) {
      return Background::kTargetHistory;
    }
    any = true;
  }
  return any ? Background::kAllowed : Background::kNoTarget;
}

void Scene::NoteTargetsDrawn(const PreparedDraw& d) {
  const XenosState& s = d.state;
  for (uint32_t i = 0; i < d.key.color_count; ++i) {
    edram_->NoteDrawn(ColorEdramKey(s, i), frame_serial_);
  }
  if (d.key.depth_format != 0) {
    edram_->NoteDrawn(DepthKey(d), frame_serial_);
  }
}

bool Scene::UpscalerRunning() const {
  return temporal_ && temporal_->active() && temporal_->frame().armed &&
         temporal_->frame().upscaler != Upscaler::kOff;
}

void Scene::NoteMenuWorld() {
  // The world, by whichever effect watches the main view (the occlusion first): a frame with no effect on
  // has none to say, and the world is not named then.
  menu_world::World world = menu_world::World::kNone;
  if (ao_ && ao_->wants_draws()) {
    world = ao_->FrameWorld();
  }
  if (world == menu_world::World::kNone && shafts_ && shafts_->wants_draws()) {
    world = shafts_->FrameWorld();
  }
  if (world == menu_world::World::kNone && car_refl_ && car_refl_->wants_draws()) {
    world = car_refl_->FrameWorld();
  }
  if (!menu_world_.Observe(world)) {
    return;
  }
  // How the world is drawn: its main depth's host samples and scale (the player's MSAA level and the scene's
  // scale reach the 4x world as they do the 2x one), the upscaler that runs, and HDR.
  EdramKey depth;
  depth.base_tiles = temporal::kMainDepthBase;
  depth.pitch = temporal::kMainPitch;
  depth.depth = 1;
  depth.format = uint8_t(xe::DepthRenderTargetFormat::kD24FS8);
  const EdramTargets::Target* target = nullptr;
  const uint32_t view_samples = temporal_ && temporal_->frame().samples ? temporal_->frame().samples
      : world == menu_world::World::kPlay ? temporal::kPlaySamples : temporal::kPauseSamples;
  for (const uint32_t samples : {view_samples,
                                 temporal::kPlaySamplesNoMsaa}) {
    depth.samples = uint8_t(samples);
    target = edram_->Find(depth);
    if (target) {
      break;
    }
  }
  std::string drawn = "no main depth target found";
  if (target) {
    drawn = std::format("{} host sample{} at {}x", target->host_samples,
                        target->host_samples == 1 ? "" : "s", target->scale.Text());
  }
  if (UpscalerRunning()) {
    drawn += std::format(", {} on the scene", UpscalerName(temporal_->frame().upscaler));
  }
  drawn += hdr::Active() ? ", HDR" : ", SDR";
  std::string occlusion = "off";
  std::string contact = "off";
  std::string bounce = "off";
  std::string shafts = "off";
  if (ao_) {
    ao_->Levels(&occlusion, &contact, &bounce);
  }
  if (shafts_) {
    shafts = shafts_->LevelName();
  }
  const std::string car_refl = car_refl_ ? car_refl_->Level() : "off";
  REXLOG_INFO("[gpu] world: {}: drawn with {}; effects: {}", menu_world::Name(world), drawn,
              menu_world::EffectsText(world, {{"ambient occlusion", occlusion},
                                              {"contact shadows", contact},
                                              {"bounce light", bounce},
                                              {"sun shafts", shafts},
                                              {"car self-reflections", car_refl}}));
}

void Scene::NoteAmbientOcclusion(const ConstantBanks::Banks& banks, const PreparedDraw& d,
                                 uint64_t vs_identity, uint64_t ps_identity, const DrawView& view) {
  if (vol_ && vol_->wants_draws()) {
    // The sun shadow collector's draws (not the main view's) tell the volumetric light the cascades and the atlas.
    vol_->OnPreparedDraw(banks, d.ps ? d.ps->features : 0u, d.shared_constants ? d.shared_constants.cpu : nullptr);
  }
  EdramKey color;
  EdramKey depth;
  const EdramKey* color0 = nullptr;
  const EdramKey* depth0 = nullptr;
  if (d.key.color_count != 0) {
    color = ColorEdramKey(d.state, 0);
    color0 = &color;
  }
  if (d.key.depth_format != 0) {
    depth = DepthKey(d);
    depth0 = &depth;
  }
  AmbientOcclusion::MainDraw draw;
  draw.match = temporal::MatchMainView(color0, depth0);
  if (!draw.match) {
    return;
  }
  draw.writes_depth = (d.key.depth & 2u) != 0;
  draw.stencil_ids = temporal::StencilIdsWritten(d.state);  // the vehicles' own motion (ao.h)
  if (screen_ && screen_->tracking()) {
    // The kind of view of the frame (the camera history keeps the play view's and the pause/map world's apart) and the main colour target's exponent bias (screen_shared.h).
    screen_->OnMainDraw(draw.match, d.state.color[0].exp_bias);
  }
  if (ao_ && ao_->wants_draws()) {
    ao_->OnMainDraw(draw, banks);
  }
  if (local_lights_ && local_lights_->wants_draws()) {
    // The units' vote (the night light intensity and the height factor of the lit shaders) and, from a shader that reads it, the street lamp grid.
    const bool reads_grid = d.ps && (d.ps->features & ShaderStore::FeatureBit(larecomp::shaderpack::kFeatureHeadlight)) != 0;
    local_lights_->OnMainDraw(banks, draw.match.color, d.shared_constants ? reinterpret_cast<const SharedConstants*>(d.shared_constants.cpu) : nullptr, reads_grid);
  }
  if (ssr_ && ssr_->wants_draws()) {
    ssr_->OnMainDraw(draw.match, banks);  // the road's wetness (VS c43.x) before the trigger
  }
  if (shafts_ && shafts_->wants_draws()) {
    shafts_->OnMainDraw(draw.match, banks, vs_identity, ps_identity, draw.stencil_ids, draw.writes_depth);
  }
  if (clouds_ && clouds_->wants_draws()) {
    clouds_->OnMainDraw(draw.match, banks, vs_identity, ps_identity, d.state.color[0].exp_bias);
  }
  if (vol_ && vol_->wants_draws()) {
    vol_->OnMainDraw(draw.match, banks, vs_identity, ps_identity, draw.stencil_ids);
  }
  if (car_refl_ && car_refl_->wants_draws()) {
    car_refl_->OnMainDraw(draw.match, draw.stencil_ids);
  }
  if (car_dump_ && car_dump_->wants_draws()) {
    CarDump::MainDraw dump;
    dump.view = &view;
    dump.banks = &banks;
    dump.state = &d.state;
    dump.shaders = &shaders_;
    dump.vs = d.vs;
    dump.primitive = d.primitive;
    dump.stencil_ids = draw.stencil_ids;
    car_dump_->OnMainDraw(dump);
  }
  if (car_frame_ && car_frame_->wants_draws()) {
    CarFrame::MainDraw frame;
    frame.view = &view;
    frame.banks = &banks;
    frame.state = &d.state;
    frame.shaders = &shaders_;
    frame.vs = d.vs;
    frame.ps = d.ps;
    frame.input_layout = d.input_layout;
    frame.geometry = &d.geometry;
    frame.primitive = d.primitive;
    frame.stencil_ids = draw.stencil_ids;
    frame.cache = geometry_;
    frame.shared = &last_shared_;  // the draw's texture slots (the environment map's, for the ray traced cars' light): Prepare uploaded them for this draw
    frame.viewport = &d.viewport;  // where the draw landed (the glass overlay repeats it: mirror_overlay.h)
    frame.world_min_depth = d.world_min_depth;
    frame.depth_word = d.key.depth;
    frame.depth_bias = d.bias.constant;
    frame.depth_bias_slope = d.bias.slope;
    frame.depth_bias_clamp = 0.0f;  // the guest draw uses no clamp
    car_frame_->OnMainDraw(frame);
  }
  if (headlights_ && headlights_->wants_draws()) {
    HeadlightRig::MainDraw lens;
    lens.view = &view;
    lens.banks = &banks;
    lens.state = &d.state;
    lens.vs = d.vs;
    lens.geometry = geometry_;
    lens.primitive = d.primitive;
    lens.stencil_ids = draw.stencil_ids;
    headlights_->OnMainDraw(lens);
  }
}

void Scene::NoteLocalShadow(const ConstantBanks::Banks& banks, const SharedConstants& shared, const PreparedDraw& d) {
  EdramKey color;
  EdramKey depth;
  const EdramKey* color0 = nullptr;
  const EdramKey* depth0 = nullptr;
  if (d.key.color_count != 0) {
    color = ColorEdramKey(d.state, 0);
    color0 = &color;
  }
  if (d.key.depth_format != 0) {
    depth = DepthKey(d);
    depth0 = &depth;
  }
  LocalShadow::MainDraw draw;
  draw.match = temporal::MatchMainView(color0, depth0);
  if (!draw.match) {
    return;
  }
  draw.key = &d.key;
  draw.vs = d.vs;
  draw.ps = d.ps;
  draw.input_layout = d.input_layout;
  draw.geometry = &d.geometry;
  draw.banks = &banks;
  draw.shared = &shared;  // the block Prepare uploaded for this draw: UploadConstants keeps it in last_shared_
  draw.ps_constants = d.ps_constants;
  draw.stencil_ids = temporal::StencilIdsWritten(d.state);
  local_shadow_->OnMainDraw(draw);
}

void Scene::NoteTemporal(const DrawView& view, const ConstantBanks::Banks& banks,
                         const PreparedDraw& d, SharedConstants& shared) {
  TemporalSystem::DrawFacts f;
  f.view = &view;
  f.state = &d.state;
  f.banks = &banks;
  f.ps = d.ps;
  f.viewport = &d.viewport;
  f.scale = d.scale;
  EdramKey color;
  EdramKey depth;
  if (d.key.color_count != 0) {
    color = ColorEdramKey(d.state, 0);
    f.color0 = &color;
  }
  if (d.key.depth_format != 0) {
    depth = DepthKey(d);
    f.depth = &depth;
  }
  if (temporal_->OnDraw(f, shared)) {
    // The anchor was taken: its passes (the scene's depth kept, the motion vectors) read products
    // the main view's resolves made, so the open render pass ends first.
    if (list_ && bound_.framebuffer) {
      list_->setFramebuffer(nullptr);
      bound_.framebuffer = nullptr;
    }
    if (temporal_->RecordAnchorPasses(list_)) {
      // They bound their own layout, pipelines and framebuffers (and an upscaler its own heaps and
      // pipeline state): the draw binds everything again. With an upscaler running, the anchor's own
      // colour fetch reads its output.
      ResetListState();
      marked_framebuffer_ = nullptr;
      temporal_->PatchAnchor(shared);
    }
  }
}

void Scene::NoteAnchorCut(const ConstantBanks::Banks& banks) {
  anchor_cut_ = std::exchange(preset_cut_, false);
  if (anchor_cut_ && temporal_ && temporal_->active()) temporal_->NoteRequestedCut();
  cut_blur_pending_ = false;
  // A menu that stops the game: the vehicles get no motion blur (cut_request.h, THE PAUSED CAR). The frame's menu state is the
  // game thread's stamp of this frame (view_context.h); a frame without one has no menu.
  const view_context::Context context = view_context::Current();
  still_vehicles_pending_ = larecomp::settings::mcla_gpu_pause_car_blur_fix.Get() &&
                            cut::VehiclesStandStill(context.menu != gbuffer::MenuState::kNone, context.session);
  if (!cut::Global().Pending()) {
    return;  // the usual frame: one atomic load
  }
  cut::CameraPose camera;
  if (!cut::CameraFromGuestBank(banks.ps.data(), &camera)) {
    return;
  }
  const cut::Requests::Taken taken = cut::Global().Take(camera);
  if (taken.expired != 0) {
    REXLOG_WARN("[gpu] cut: {} cut(s) the game asked for were never met by an anchor's camera in {} frames (the first: request {}, "
                "game frame {}): dropped; their frames got the renderer's own cut rule only",
                taken.expired, cut::kGiveUpAfter, taken.expired_serial, taken.expired_game_frame);
  }
  if (!taken.hit) {
    return;
  }
  anchor_cut_ = true;
  cut_blur_pending_ = true;
  ++cut_frames_;
  REXLOG_INFO("[gpu] cut: guest frame {} is the game's frame {} (request {}, found {} anchor(s) after it was asked for{}): the temporal "
              "history and the occlusion's start again, {} (cut #{})",
              frame_serial_, taken.game_frame, taken.serial, taken.age,
              taken.skipped != 0 ? std::format(", {} older request(s) went with it", taken.skipped) : std::string(),
              larecomp::settings::mcla_cam_cut_blur_fix.Get() ? "the motion blur's previous matrices are made this frame's own"
                                                 : "the motion blur keeps the game's matrices (mcla_cam_cut_blur_fix is off)",
              cut_frames_);
  if (temporal_ && temporal_->active()) {
    temporal_->NoteRequestedCut();
  }
}

void Scene::NeutralizeAnchorBlur(const ConstantBanks::Banks& banks, PreparedDraw& d) {
  const bool cut_frame = std::exchange(cut_blur_pending_, false) && larecomp::settings::mcla_cam_cut_blur_fix.Get();
  const bool still_vehicles = std::exchange(still_vehicles_pending_, false);
  const int first_slot = cut::BlurFirstSlot(larecomp::settings::disable_motion_blur.Get(), cut_frame, still_vehicles);
  if (first_slot == cut::kBlurKept) {
    return;
  }
  static_assert(sizeof(float) * 256 * 4 == guest::kConstantBankBytes, "the pixel bank is 256 registers of 4 floats");
  alignas(16) float host[256 * 4];
  SwapBankToHost(banks.ps.data(), reinterpret_cast<uint8_t*>(host));
  if (!cut::NeutralizeMotionBlur(host, uint32_t(first_slot))) {
    if (cut_blur_refused_++ < 4) {
      REXLOG_WARN("[gpu] the anchor's view-projection or frame size (c8 to c11, c62) is not usable: the motion blur keeps the game's "
                  "own matrices on this frame");
    }
    return;
  }
  if (still_vehicles && paused_blur::Keeps(larecomp::settings::mcla_gpu_pause_car_blur_keep.Get(),
                                           larecomp::settings::disable_motion_blur.Get())) {
    paused_blur_written_ = paused_blur_.Paused(host, larecomp::settings::mcla_gpu_pause_car_blur_steady.Get());
  }
  UploadSpan span = upload_->Allocate(slot_, guest::kConstantBankBytes, kConstantAlignment);
  if (!span) {
    return;  // the draw keeps the constants UploadConstants gave it
  }
  std::memcpy(span.cpu, host, guest::kConstantBankBytes);
  d.ps_constants = span;
}

// A frame of play (no menu, or an online session, where a menu stops nothing): each vehicle part's motion is kept for a pause.
void Scene::NotePlayMotion(const ConstantBanks::Banks& banks) {
  const view_context::Context context = view_context::Current();
  if (!view_context::HasStamp() || !(context.step > 0.0f) || paused_blur_frame_ == frame_serial_ ||
      cut::VehiclesStandStill(context.menu != gbuffer::MenuState::kNone, context.session)) {
    return;
  }
  paused_blur_frame_ = frame_serial_;
  if (!paused_blur::Keeps(larecomp::settings::mcla_gpu_pause_car_blur_keep.Get(),
                          larecomp::settings::disable_motion_blur.Get())) {
    paused_blur_.Forget();
    return;
  }
  temporal::VehicleMotion motion;
  temporal::ReadVehicleMotion(banks.ps.data(), paused_blur_.ids(), &motion);
  float host[256 * 4];
  SwapBankToHost(banks.ps.data(), reinterpret_cast<uint8_t*>(host));
  temporal::Mat4 camera;
  const bool cameras = paused_blur::CameraMotion(host, double(context.step), &camera);
  paused_blur_.Play(motion.valid, motion.world, cameras ? &camera : nullptr, double(context.step));
  if (larecomp::settings::mcla_gpu_motion_blur_log.Get()) {
    double moved = 0.0;  // how far the camera went, at its own place
    if (cameras) {
      double squared = 0.0;
      for (int c = 0; c < 3; ++c) {
        double to = camera.m[3][c];
        for (int r = 0; r < 3; ++r) {
          to += double(host[15 * 4 + r]) * camera.m[r][c];
        }
        squared += (to - double(host[15 * 4 + c])) * (to - double(host[15 * 4 + c]));
      }
      moved = std::sqrt(squared);
    }
    REXLOG_INFO("[gpu] motion blur: frame {} camera read {} moved {:.3f}", frame_serial_, cameras ? 1 : 0, moved);
  }
}

void Scene::LogAnchorBlur(const PreparedDraw& d, bool held) {
  const uint32_t ids = paused_blur_.ids();
  float host[256 * 4];
  std::memcpy(host, d.ps_constants.cpu, sizeof(host));
  double vehicle = 0.0;
  uint32_t vehicles = 0;
  for (uint32_t k = cut::kFirstVehicleSlot; k < cut::kBlurSlots; ++k) {
    if (!(ids & (1u << k))) {
      continue;
    }
    ++vehicles;
    const double length = cut::BlurStreakPixels(host, k);
    if (!(length <= vehicle)) {
      vehicle = length;
    }
  }
  REXLOG_INFO("[gpu] motion blur: frame {} menu {} held {} vehicles {} streak {:.4f} world {:.4f} kept {}", frame_serial_,
              view_context::MenuName(view_context::Current().menu), held ? 1 : 0, vehicles, vehicle, cut::BlurStreakPixels(host, 0),
              paused_blur_written_);
}

void Scene::ApplyFetch(const FetchMemo& m, uint32_t slot, SharedConstants& sc) {
  if (!m.is_texture) {
    return;
  }
  sc.sampler[slot] = m.sampler;
  switch (xe::DataDimension(m.dimension)) {
    case xe::DataDimension::k3D:
      sc.texture_3d[slot] = m.texture;
      break;
    case xe::DataDimension::kCube:
      sc.texture_cube[slot] = m.texture;
      break;
    default:  // k1D (refused by the cache: the 2D null), k2DOrStacked
      sc.texture_2d[slot] = m.texture;
      break;
  }
}

int32_t Scene::SceneBias() {
  if (scene_bias_serial_ != frame_serial_) {
    scene_bias_serial_ = frame_serial_;
    scene_bias_ = 0;
    const bool xess = temporal_ && temporal_->SceneUpscaler() == Upscaler::kXeSS;
    const auto extra = larecomp::settings::mcla_gpu_scene_extra_bias.Get();
    if (edram_->SceneApart()) {
      // The scene's textures pick their mip levels from a picture smaller than the output: the
      // levels the output's size would have picked are log2(render / output) lower. One more
      // level on top is what AMD's guide recommends for FSR (mcla_gpu_scene_extra_bias). A fetch
      // constant's own bias is added to it by the sampler.
      scene_bias_ = upscaler_math::SceneMipBias(edram_->SceneScale().value(),
                                                edram_->resolution_scale().value(),
                                                extra, xess);
    }
    if (scene_bias_ != scene_bias_logged_) {
      scene_bias_logged_ = scene_bias_;
      REXLOG_INFO("[gpu] scene: the scene's textures are sampled {:+.3f} levels of detail from the "
                  "output's pick ({}; render scale {} over output scale {}, extra {:+.2f} from "
                  "mcla_gpu_scene_extra_bias)",
                  double(scene_bias_) / 32.0, scene_bias_ == 0 ? "no bias" : "log2(render / output) + extra",
                  edram_->SceneApart() ? edram_->SceneScale().value() : 1.0,
                  edram_->SceneApart() ? edram_->resolution_scale().value() : 1.0,
                  xess ? 0.0f : extra);
    }
  }
  return scene_bias_;
}

void Scene::FillTextureTables(const DrawView& view, uint32_t fetch_mask, uint32_t surface_fetch_mask, Scale scale,
                              SharedConstants& sc, int32_t bias) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kTextureTables);
  // Write notifications first: a memoized binding must not outlive a write.
  textures_->Sync();
  // Keep the key representation and dword decoding on the same frame setting.
  const bool raw_fetch_keys = fetch_memo_raw_;
  for (uint32_t mask = fetch_mask; mask != 0; mask &= mask - 1) {
    const uint32_t slot = uint32_t(std::countr_zero(mask));
    const bool surface_pixel_fetch = (surface_fetch_mask & (1u << slot)) != 0;
    uint32_t dwords[6];
    const void* key = raw_fetch_keys ? view.FetchBytes(slot) : static_cast<const void*>(dwords);
    //
    if (!raw_fetch_keys) {
      view.FetchGroup(slot, dwords);
    }
    const auto holds = [&](const FetchMemo& m) {
      return m.epoch == textures_->epoch() && (m.frame == 0 || m.frame == frame_serial_) &&
             m.generation == textures_->ProductGeneration(m.page) && m.scale == scale &&
             m.bias == bias && m.surface_pixel_fetch == surface_pixel_fetch && m.key.Matches(key);
    };
    // The slot's last entry first, then the set.
    FetchMemo* hit = nullptr;
    FetchMemo* victim = nullptr;
    if (last_fetch_[slot] && holds(*last_fetch_[slot])) {
      hit = last_fetch_[slot];
    } else {
      if (raw_fetch_keys) {
        view.FetchGroup(slot, dwords);
      }
      uint64_t h = 0;
      for (uint32_t d : dwords) {
        h = (h ^ d) * 0x9E3779B97F4A7C15ull;
      }
      const size_t set_index = (size_t(h >> 40) ^ size_t(surface_pixel_fetch)) & (kFetchMemoSets - 1);
      FetchMemo* set = &fetch_memo_[set_index * kFetchMemoWays];
      victim = set;
      for (size_t way = 0; way < kFetchMemoWays; ++way) {
        FetchMemo& candidate = set[way];
        if (holds(candidate)) {
          hit = &candidate;
          break;
        }
        if (candidate.used < victim->used) {
          victim = &candidate;
        }
      }
    }
    if (hit) {
      if (watch::Active() && hit->is_texture) {
        view.FetchGroup(slot, dwords);
        const TextureFetch fetch = ReadTextureFetch(dwords);
        if (watch::TouchesKey(fetch.key)) {
          watch::Log(std::format("fetch s{} ps {:016x} {} -> memoized texture slot {}", slot,
                                 watch::CurrentPs(), fetch.key.Describe(), hit->texture));
        }
      }
      last_fetch_[slot] = hit;
      hit->used = ++fetch_memo_clock_;
      ++window_.fetch_memo_hits;
      if (hit->is_texture) {
        ++window_.fetches;
      } else {
        ++window_.fetch_not_texture;
      }
      ApplyFetch(*hit, slot, sc);
      continue;
    }
    FetchMemo& m = *victim;
    const TextureFetch fetch = ReadTextureFetch(dwords);
    FetchMemo fresh;
    fresh.key.Set(key);
    fresh.is_texture = fetch.is_texture;
    fresh.surface_pixel_fetch = surface_pixel_fetch;
    if (!fetch.is_texture) {
      // The shader samples a slot the guest left without a texture: the null
      // texture is read, as an invalid fetch reads zeros.
      ++window_.fetch_not_texture;
    } else {
      ++window_.fetches;
      // Only 2D textures are made (100% of the measured fetches);
      // the cache logs any other dimension once and the null of its dimension
      // is bound.
      const TextureCache::Binding bound = textures_->Bind2D(fetch, scale, list_);
      fresh.from_product = bound.from_product;
      if (census_scale_ && bound.from_product && !bound.product_scale.none() &&
          bound.product_scale != scale) {
        ++window_.census_scale_reads;
        NoteScaleRead(census_scale_logged_, fetch, dwords, bound, scale);
      }
      // A texture mod's replacement has its own size and mips: the fetch's
      // range moves by the size ratio and stays inside the replacement's chain.
      uint32_t mip_min = fetch.mip_min;
      uint32_t mip_max = fetch.mip_max;
      if (bound.replaced) {
        const int32_t top = int32_t(bound.levels) - 1;
        mip_min = uint32_t(std::clamp(int32_t(mip_min) + bound.lod_shift, 0, top));
        mip_max = uint32_t(std::clamp(int32_t(mip_max) + bound.lod_shift, 0, top));
      }
      const bool bound_2d = (bound.slot & ~kTextureGammaBit) != kNullTexture2DSlot &&
                            fetch.key.dimension == uint8_t(xe::DataDimension::k2DOrStacked) && !fetch.key.stacked;
      const bool depth_format = fetch.key.format == uint32_t(xe::TextureFormat::k_24_8) ||
                                fetch.key.format == uint32_t(xe::TextureFormat::k_24_8_FLOAT);
      const bool surface_sample = aniso::SurfaceSample(surface_pixel_fetch, bound_2d, bound.from_product, depth_format);
      fresh.sampler = samplers_->Get(dwords, mip_min, mip_max, surface_sample, bias, bound.linear_filter);
      if (watch::Active() && watch::TouchesKey(fetch.key)) {
        watch::Log(std::format("fetch s{} ps {:016x} {} -> texture slot {}{}{}", slot,
                               watch::CurrentPs(), fetch.key.Describe(), bound.slot,
                               bound.from_product ? " (product or resolve memory)" : "",
                               bound.per_frame ? ", per frame" : ""));
      }
      if (bound.list_state_changed) {
        // A decode from the resolve memory drew into its own target with its
        // own pipeline state: the draw binds everything again.
        ResetListState();
        marked_framebuffer_ = nullptr;
      }
      const uint32_t gamma_bit = fetch.gamma ? kTextureGammaBit : 0u;
      fresh.dimension = fetch.key.dimension;
      switch (xe::DataDimension(fetch.key.dimension)) {
        case xe::DataDimension::k3D:
          fresh.texture = kNullTexture3DSlot | gamma_bit;
          break;
        case xe::DataDimension::kCube:
          fresh.texture = kNullTextureCubeSlot | gamma_bit;
          break;
        default:
          fresh.texture = bound.slot;
          break;
      }
      fresh.frame = bound.per_frame ? frame_serial_ : 0;
      fresh.page = fetch.key.base_page ? fetch.key.base_page : fetch.key.mip_page;
      fresh.generation = textures_->ProductGeneration(fresh.page);
    }
    fresh.epoch = textures_->epoch();
    fresh.scale = scale;
    fresh.bias = bias;
    fresh.used = ++fetch_memo_clock_;
    m = fresh;
    last_fetch_[slot] = &m;
    ApplyFetch(m, slot, sc);
  }
}

bool Scene::UploadConstants(uint32_t device, uint64_t ps_identity, const ConstantBanks::Banks& banks,
                            const SharedConstants& shared, PreparedDraw& d) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kConstantsUpload);
  if (!upload_) {
    return false;
  }
  DeviceUpload& u = last_device_upload_.Find(device_uploads_, device, device_cache_);
  const bool vs_dirty = u.vs_version != banks.vs_version;
  const bool ps_dirty = u.ps_version != banks.ps_version;
  constexpr uint64_t kBankBytes = guest::kConstantBankBytes;
  static_assert(kBankBytes % kConstantAlignment == 0);
  UploadSpan pair;
  if (batch_constant_banks_ && vs_dirty && ps_dirty) {
    // CHECK: validate the two constant-bank offsets with both API debug layers.
    pair = upload_->TryAllocateCurrent(slot_, 2 * kBankBytes, kConstantAlignment);
  }
  if (vs_dirty) {
    const UploadSpan span = pair ?
        UploadSpan{pair.buffer, pair.offset, pair.cpu, kBankBytes, pair.device_address} :
        upload_->Allocate(slot_, kBankBytes, kConstantAlignment);
    if (!span) {
      return false;
    }
    SwapBankToHost(banks.vs.data(), span.cpu);
    u.vs = span;
    u.vs_version = banks.vs_version;
    ++window_.constant_uploads;
    window_.upload_bytes += guest::kConstantBankBytes;
  }
  if (ps_dirty) {
    const UploadSpan span = pair ?
        UploadSpan{pair.buffer, pair.offset + kBankBytes, pair.cpu + kBankBytes,
                   kBankBytes, pair.device_address + kBankBytes} :
        upload_->Allocate(slot_, kBankBytes, kConstantAlignment);
    if (!span) {
      return false;
    }
    SwapBankToHost(banks.ps.data(), span.cpu);
    u.ps = span;
    u.ps_version = banks.ps_version;
    ++window_.constant_uploads;
    window_.upload_bytes += guest::kConstantBankBytes;
  }
  if (!last_shared_span_ || std::memcmp(&last_shared_, &shared, sizeof(shared)) != 0) {
    UploadSpan span = upload_->Allocate(slot_, sizeof(SharedConstants), kConstantAlignment);
    if (!span) {
      return false;
    }
    std::memcpy(span.cpu, &shared, sizeof(shared));
    last_shared_ = shared;
    last_shared_span_ = span;
    ++window_.shared_uploads;
    window_.upload_bytes += sizeof(SharedConstants);
  }
  d.vs_constants = u.vs;
  d.ps_constants = u.ps;
  // A draw of the rear view mirror's: inside its redirected phase, or into its rectangle of the main target.
  const mirror_draws::Rect mirror_rect = mirror_draws::Current();
  const bool mirror = (mirror_view_ && mirror_view_->redirecting()) ||
                      (mirror_rect.valid() && mirror_draws::MatchesViewport(mirror_rect, d.viewport.viewport.x, d.viewport.viewport.y,
                                                                            d.viewport.viewport.width, d.viewport.viewport.height,
                                                                            d.scale.n));
  if (clouds_ && clouds_->NeedsSkyConstantPatch(ps_identity, mirror)) {
    const UploadSpan patched = upload_->Allocate(slot_, kBankBytes, kConstantAlignment);
    if (patched) {
      SwapBankToHost(banks.ps.data(), patched.cpu);
      clouds_->PatchSkyConstants(ps_identity, patched.cpu);
      d.ps_constants = patched;
      window_.upload_bytes += guest::kConstantBankBytes;
    }
  }
  d.shared_constants = last_shared_span_;
  return true;
}

void Scene::FillVariantBlock(uint32_t feature, const ConstantBanks::Banks& banks, const PreparedDraw& d, uint8_t* out, uint32_t size) {
  namespace sp = larecomp::shaderpack;
  switch (feature) {
    case sp::kFeatureToneCurve: {
      static_assert(sizeof(hdr_tonemap_rules::ToneCurveConstants) ==
                    sp::chain::LayoutConstants(sp::chain::FeatureBit(sp::kFeatureToneCurve)).windows[0].bytes);
      std::memcpy(out, &d.tone_constants, sizeof(d.tone_constants));
      return;
    }
    case sp::kFeatureShadowFilter: {
      static_assert(sizeof(shadow_filter::ShadowFilterConstants) ==
                    sp::chain::LayoutConstants(sp::chain::FeatureBit(sp::kFeatureShadowFilter)).windows[0].bytes);
      // The atlas the lookup reads is as fine as the cascades are made now (the sun shadows side view,
      // side_view_shadow.cpp: 1x, 2x, 3x): the radius follows it, so the filter keeps its width in atlas texels
      // and its edge is that much narrower in the world. The class's scale is what the cascade targets and
      // their products are at (a member that could not be made at the setting's scale lowers the whole class,
      // EdramTargets::FallBackSideView), and it moves between two frames, before the cascades are drawn.
      shadow_filter::SetAtlasRadiusScale(
          shadow_filter::AtlasRadiusScale(edram_->side_scales()[SideView::kShadow]));
      // The noise moves from frame to frame only while a temporal upscaler works on the frame (its history
      // averages it out); without one the pattern stays where it is.
      const shadow_filter::ShadowFilterConstants block =
          shadow_filter::CurrentConstants(UpscalerRunning(), scene_noise::NoiseIndex(frame_serial_));
      std::memcpy(out, &block, sizeof(block));
      return;
    }
    case sp::kFeatureCarSelfRefl:
    case sp::kFeatureCarChrome: {
      // The paint's and the chrome's (the same history image and numbers): the game's paint, with no history to read, until the frame has one.
      static_assert(sizeof(car_selfrefl::CarSelfReflConstants) ==
                    sp::chain::LayoutConstants(sp::chain::FeatureBit(sp::kFeatureCarSelfRefl)).windows[0].bytes);
      static_assert(sizeof(car_selfrefl::CarSelfReflConstants) ==
                    sp::chain::LayoutConstants(sp::chain::FeatureBit(sp::kFeatureCarChrome)).windows[0].bytes);
      car_selfrefl::CarSelfReflConstants block = car_selfrefl::OffConstants();
      if (car_refl_) {
        // The mirror draws the cars into the main colour target with a camera that looks backwards: not the main view.
        const bool main_view = d.key.color_count != 0 && temporal::MainColorSamples(ColorEdramKey(d.state, 0)) != 0 &&
                               !(mirror_view_ && mirror_view_->redirecting()) &&
                               !gbuffer::IsSubViewport(uint32_t(std::abs(d.state.viewport[0]) * 2.0f), d.state.surface_pitch);
        car_refl_->FillConstants(d.state, UpscalerRunning(), d.ps ? d.ps->key : 0, &block, main_view ? banks.vs.data() : nullptr);
      }
      if (d.ps && d.ps->key == sp::kCarPaint.key && larecomp::settings::mcla_gpu_specular_occlusion.Get() &&
          d.key.color_count != 0 && temporal::MainColorSamples(ColorEdramKey(d.state, 0)) != 0) {
        block.c[3] |= spec_occlusion::kPaintFlag;
      }
      std::memcpy(out, &block, sizeof(block));
      return;
    }
    case sp::kFeatureUiSharp: {
      static_assert(sizeof(ui_sharp::UiSharpConstants) ==
                    sp::chain::LayoutConstants(sp::chain::FeatureBit(sp::kFeatureUiSharp)).windows[0].bytes);
      const ui_sharp::UiSharpConstants block = ui_sharp::ConstantsFor(ui_sharp::Strength(), d.ui_sharp_slots);
      std::memcpy(out, &block, sizeof(block));
      return;
    }
    case sp::kFeatureHeadlight: {
      // The frame's lights (headlight_rig.h). Without a rig the block is zeros: no light, count 0.
      static_assert(sizeof(headlight_rules::HeadlightConstants) ==
                    sp::chain::LayoutConstants(sp::chain::FeatureBit(sp::kFeatureHeadlight)).windows[0].bytes);
      if (!headlights_) {
        std::memset(out, 0, size);
        return;
      }
      // The block of the rig, or (mcla_gpu_light_frame bit 1, LU-4a) the same bytes projected from the light manager's frame.
      const headlight_rules::HeadlightConstants* from_frame = light_manager_ ? light_manager_->HeadlightBlock() : nullptr;
      headlight_rules::HeadlightConstants block = from_frame ? *from_frame : headlights_->Block();
      // The lamp's size and the footprint of the shadow lookup (the settings, live).
      headlight_rules::SetShadowKernel(&block, headlight_rig::CurrentBeam(), larecomp::gpu::shadow_filter::MakeParams(0.01 * larecomp::settings::mcla_gpu_headlight_shadow_lamp_cm.Get(),
                                                                                        int(larecomp::settings::mcla_gpu_headlight_shadow_kernel.Get())));
      // The camera as this draw's own pixel constants say: c15 is row 3 of the view inverse (the position). A pass with another camera (a reflection map) is lit
      // right too; a bank that holds no number keeps the frame's.
      const uint8_t* ps_bank = banks.ps.data();
      float camera[3];
      bool finite = true;
      for (uint32_t c = 0; c < 3; ++c) {
        camera[c] = std::bit_cast<float>(LoadBe32(ps_bank + 15 * 16 + c * 4));
        finite = finite && std::isfinite(camera[c]);
      }
      if (finite) {
        std::memcpy(block.camera, camera, sizeof(camera));
      }
      std::memcpy(out, &block, sizeof(block));
      headlights_->NoteVariantDraw(sp::chain::SpecOf(d.key.ps_variant) != 0);
      return;
    }
    case sp::kFeatureGBuffer: {
      // The planes the frame writes (gbuffer_types.h kModeWrite*: the host's per-draw switch; a plane whose bit is clear is written as "no data"), the camera rows for the
      // derivative normal (the permission bit kModeDerivativeNormal is set with them), the back face flip for a two sided draw (cull none), and the draw's material word. The
      // draws that carry no sidecar never get here (no word).
      static_assert(sizeof(gbuffer::GBufferConstants) ==
                    sp::chain::LayoutConstants(sp::chain::FeatureBit(sp::kFeatureGBuffer)).windows[0].bytes);
      gbuffer::GBufferConstants block;
      const bool camera = FillGBufferCamera(&block, d);
      if (gbuffer_) {
        gbuffer_->NoteCameraRows(camera);
      }
      const bool two_sided = (d.key.raster & 0xFu) == uint32_t(plume::RenderCullMode::NONE);
      block.mode = gbuffer::ModeBits(d.gbuffer_zero_planes ? 0u : (gbuffer_ ? gbuffer_->plan().written : gbuffer::PlaneBit(gbuffer::kPlaneNormal)),
                                     camera && !d.gbuffer_zero_planes, two_sided && !d.gbuffer_zero_planes);
      // The draw's material word (gbuffer_material.h): its pixel shader's class and flags, the smoothness from the SpecularExponent in the pixel or the vertex shader's own
      // constants, the alpha test twin's flag. A shader the table does not have (or no table: the pack was built before it existed) gets the default word.
      // CHECK: this hunk was not compiled with the rest of Scene (no build in this package); the table's own code, the builder's file and the tests were.
      gbuffer_materials_.EnsureLoaded(shaders_.folder());
      block.material = gbuffer_materials_.WordFor(d.ps ? d.ps->key : 0, d.vs ? d.vs->key : 0, banks.ps, banks.vs, sp::chain::SpecOf(d.key.ps_variant) != 0);
      // The texture's row on top of it (gbuffer_materials.h): a texture that says it is glass, chrome or wet asphalt, or how rough it is; the census counts the draw.
      block.material = gbuffer_texmat_.Finish(block.material, d.gbuffer_texture, d.ps ? d.ps->key : 0, d.geometry.count);
      if (!d.gbuffer_zero_planes) block.mode |= gbuffer::VehicleLampGridMode(d.ps ? d.ps->key : 0);
      if (!d.gbuffer_zero_planes && larecomp::settings::aa_custom_rt_lighting_fixes.Get() && d.ps != nullptr) {
        block.mode |= gbuffer::LampGridMode(d.ps->key, d.ps->texture_fetch_mask, d.ps->features,
                                            ShaderStore::FeatureBit(larecomp::shaderpack::kFeatureHeadlight));
      }
      block.frame = uint32_t(frame_serial_);
      std::memcpy(out, &block, sizeof(block));
      return;
    }
    default:
      break;
  }
  // A feature with a block of constants and no case above: the shader would read what was in the upload memory. Zero is "off" for every
  // block the table has today; say it once.
  std::memset(out, 0, size);
  static uint32_t reported = 0;
  if ((reported & sp::chain::FeatureBit(feature)) == 0) {
    reported |= sp::chain::FeatureBit(feature);
    REXLOG_ERROR("[gpu] scene: the feature {} of the variant pack has {} bytes of constants and Scene::FillVariantBlock has no case for it "
                 "(zeros are uploaded; reported once)", feature, size);
  }
}

bool Scene::UploadVariantConstants(const ConstantBanks::Banks& banks, const SharedConstants& shared, PreparedDraw& d, uint32_t ps_word) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kVariantConstants);
  namespace chain = larecomp::shaderpack::chain;
  const uint32_t features = chain::FeaturesOf(ps_word);
  const chain::ConstantsLayout layout = chain::LayoutConstants(features);
  using Result = decltype(variant_uploads_)::Result;
  const Result result = variant_uploads_.Upload(
      features, layout, shared, d.shared_constants,
      [&](const chain::ConstantsWindow& window, uint8_t* out) {
        FillVariantBlock(window.feature, banks, d, out, window.bytes);
      },
      [&](uint32_t bytes) {
        return upload_ ? upload_->Allocate(slot_, bytes, kConstantAlignment) : UploadSpan{};
      });
  if (result == Result::kUploaded) {
    ++window_.shared_uploads;
    window_.upload_bytes += layout.total_bytes;
  }
  return result != Result::kFailed;
}

PipelineKey Scene::GBufferKey(const XenosState& state, const DrawRecord& r, PreparedDraw& d) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kGBufferKey);
  PipelineKey key = d.key;
  d.gbuffer_attached = false;
  d.gbuffer_variant = 0;
  d.gbuffer_planes = 0;
  d.gbuffer_mode = gbuffer::PlaneMode::kNone;
  d.gbuffer_zero_planes = false;
  const gbuffer::FramePlan& plan = gbuffer_->plan();
  gbuffer::DrawFacts facts;
  facts.context = view_context::Current();
  facts.active = true;
  facts.window_open = gbuffer_->Gate() != gbuffer::Window::Gate::kClosed;
  facts.planes = plan.attached;
  facts.per_target_blend = gbuffer_->caps().per_target_blend;
  facts.masked_attach = gbuffer_->masked_attach();
  facts.guest_color_count = d.key.color_count;
  facts.has_depth = d.key.depth_format != 0;
  facts.rt0_blended = (d.key.blend[0] & 0xFu) != 0;
  facts.depth_writes = gbuffer::WritesDepth(d.key.depth);
  if (facts.rt0_blended && d.ps) {
    // A pane row in the variant tables (day, night or car glass, window and water including xCityWindowLOD and xCityLampGlassTint) clears the planes to no data.
    // Other blended draws (chrome, underbody, alpha body parts, lamp glass) write their own surface.
    gbuffer_materials_.EnsureLoaded(shaders_.folder());
    const gbuffer::MaterialRecord* material = gbuffer_materials_.Find(d.ps->key);
    facts.blended_pane = material && material->pane;
  }
  facts.rt0_write_mask = (d.key.blend[0] >> 28) & 0xFu;
  facts.rt0_writes = facts.rt0_write_mask != 0;
  facts.ps_variant_before = d.key.ps_variant;
  // Which view the draw is in. The main view is the colour identity AND the depth identity at the same samples: the frame context distinguishes online play from the 4x menu world, the
  // side views (cascades, environment map, reflections) by their other identities, a main colour with another depth is not the view, and a draw whose viewport is a window of the target
  // (the rear view mirror's phase: hooks/rear_view.cpp) is not the whole view. A cutscene's frames have no sidecar at all (active()).
  if (d.key.color_count >= 1) {
    const EdramKey color_key = ColorEdramKey(state, 0);
    const uint32_t color_samples = temporal::MainColorSamples(color_key);
    facts.main_samples = color_samples;
    if (color_samples != 0) {
      facts.window_open &= gbuffer_->AllowsMainSamples(color_samples);
      if (gbuffer::IsPauseWorld(color_samples, view_context::Current()) && !scene_marker_seen_ && gbuffer_->CarriesPauseSidecar()) {
        // The pause clear prepares the images. If a draw needs a larger or
        // differently scaled target, let it use the guest framebuffer.
        const EdramTargets::Target* target = edram_->Find(color_key);
        const uint32_t bottom = (state.scissor_br >> 16) & 0x7FFFu;
        facts.pause_fx = target && target->texture && target->height >= bottom && target->scale == d.scale &&
                         target->host_samples == d.key.sample_count;
      }
    }
    if (color_samples != 0 && facts.has_depth) {
      facts.depth_is_main = temporal::MainDepthSamples(DepthEdramKey(state)) == color_samples;
    }
    if (color_samples != 0 && !state.clip.clip_disable && state.vte.vport_x_scale_ena) {
      // The guest viewport's width: twice its x scale (viewport.cpp); with the viewport transform off (screen space rectangles) the draw is the whole target's.
      facts.sub_view = gbuffer::IsSubViewport(uint32_t(std::abs(state.viewport[0]) * 2.0f), state.surface_pitch);
    }
  }
  // The word the draw's shader takes with the G-buffer's stage on top of the features the draw has (the headlight's, on the lit shaders that have both): the best word
  // of the pack for those features, kept only when it has the G-buffer's and every feature the draw already had; the pack decides what composes.
  namespace chain = larecomp::shaderpack::chain;
  namespace hp = larecomp::gpu::headlight_pass;
  struct GBufferWord {
    uint32_t word = 0;     // the pixel word with the G-buffer's stage, 0: the pack has none that keeps the asked features
    uint32_t vs_word = 0;  // the vertex word to pair with it
  };
  const auto pick_word = [&](uint32_t asked) {
    GBufferWord out;
    out.vs_word = d.key.vs_variant;
    if (!d.ps || (d.ps->features & ShaderStore::FeatureBit(larecomp::shaderpack::kFeatureGBuffer)) == 0) {
      return out;
    }
    if (!larecomp::settings::aa_custom_rt_lighting_fixes.Get() && gbuffer::IsNightClearShaderKey(d.ps->key)) {
      return out;
    }
    const uint32_t word = shaders_.ChooseVariant(*d.ps, chain::FeaturesOf(asked) | chain::FeatureBit(larecomp::shaderpack::kFeatureGBuffer), chain::SpecOf(asked), d.vs,
                                                 d.key.vs_variant, &out.vs_word);
    if (chain::HasFeature(word, larecomp::shaderpack::kFeatureGBuffer) && (chain::FeaturesOf(word) & chain::FeaturesOf(asked)) == chain::FeaturesOf(asked)) {
      out.word = word;
      // The day stage's vertex word (gbuffer_day.h, feature kFeatureGBufferVs): the road, the tunnel road and the foliage props' vertex shaders also export the vertex normal
      // (TEXCOORD15, which their pixel shaders' G-buffer words read where it is there and replace by a derivative normal where it is not). No pixel word needs it, so the pack's
      // `needs` never asks for it: this is the pairing, made when the draw's vertex shader has the word (for its own spec variant: the packed normal twin). A draw that gets no
      // sidecar keeps its own vertex word (the key below is only used when the draw attaches).
      //
      //
      if (d.vs && chain::FeaturesOf(out.vs_word) == 0) {
        const uint32_t gb_vs = chain::Word(chain::FeatureBit(larecomp::shaderpack::kFeatureGBufferVs), chain::SpecOf(out.vs_word));
        if (d.vs->HasWord(gb_vs)) {
          out.vs_word = gb_vs;
        }
      }
    }
    return out;
  };
  //
  GBufferWord chosen;
  gbuffer::DrawDecision decision = gbuffer::Decide(facts, [&] {
    chosen = pick_word(facts.ps_variant_before);
    return chosen.word;
  });
  // In pass mode, keep the requested forward headlight variant unless the deferred pass will light the draw's
  // pixels: then the draw is the one the first version of the route made (the word without the headlight, with the G-buffer's stage when it writes), so that every pixel is lit once.
  bool forward_dropped = false;
  uint32_t dropped_word = 0;  // the draw's word without the headlight, for a draw that drops it and does not write the planes (a blend that masks them)
  if (headlight_rig::CurrentRoute() == hp::Route::kPass && chain::HasFeature(d.key.ps_variant, larecomp::shaderpack::kFeatureHeadlight)) {
    uint32_t without = chain::Word(chain::FeaturesOf(d.key.ps_variant) & ~chain::FeatureBit(larecomp::shaderpack::kFeatureHeadlight), chain::SpecOf(d.key.ps_variant));
    if (chain::FeaturesOf(without) != 0 && !(d.ps && d.ps->HasWord(without))) {
      without = chain::SpecOf(without);  // the pack has no word of the other features alone: the main pack's shader
    }
    gbuffer::DrawFacts pass_facts = facts;
    pass_facts.ps_variant_before = without;
    GBufferWord pass_word;
    const gbuffer::DrawDecision pass_decision = gbuffer::Decide(pass_facts, [&] {
      pass_word = pick_word(without);
      return pass_word.word;
    });
    hp::DrawCover cover;
    switch (pass_decision.mode) {
      case gbuffer::PlaneMode::kWrite: cover.carry = hp::Carry::kWrite; break;
      case gbuffer::PlaneMode::kMask: cover.carry = hp::Carry::kMask; break;
      case gbuffer::PlaneMode::kClear: cover.carry = hp::Carry::kClear; break;
      case gbuffer::PlaneMode::kNone: cover.carry = hp::Carry::kNone; break;
    }
    constexpr uint32_t kPassPlanes = gbuffer::PlaneBit(gbuffer::kPlaneNormal) | gbuffer::PlaneBit(gbuffer::kPlaneAlbedo);
    cover.planes_ready = (plan.attached & kPassPlanes) == kPassPlanes;
    gbuffer_materials_.EnsureLoaded(shaders_.folder());
    cover.shader_lit = !d.ps || gbuffer_materials_.PassLights(d.ps->key);
    if (hp::DropsForwardStage(hp::Route::kPass, cover)) {
      forward_dropped = true;
      dropped_word = without;
      facts = pass_facts;
      chosen = pass_word;
      decision = pass_decision;
      if (headlights_) {
        headlights_->NoteDroppedDraw();
      }
    }
  }
  gbuffer_->NoteDraw(decision.why, r.ps_identity, facts.main_samples);
  if (!decision.attach()) {
    return key;
  }
  // The planes are the colour slots after the guest's one, each in its format and with the blend state of what the draw does to them: a writer's is no blend and every channel
  // of the plane, a clear's ZERO / ZERO (the pixels it draws become "no data"), a mask's write mask 0. Where the backend has one blend state for all targets (D3D12 until the Plume fix) only
  // writers get here and the slots' states are the writer's.
  static_assert(gbuffer::kMaxColourSlots <= kColorTargetCount, "the guest's colour and the planes fit the pipeline key's slots");
  // Each plane's write mask is its own channels' (gbuffer_rules.h BlendFor(mode, plane): the normal and the material R and G, the albedo and the lit weight all four).
  uint32_t slot = d.key.color_count;
  for (uint32_t p = 0; p < gbuffer::kPlaneCount; ++p) {
    if ((plan.attached & (1u << p)) == 0) {
      continue;
    }
    const gbuffer::PlaneBlend plane_blend = gbuffer::BlendFor(decision.mode, gbuffer::Plane(p));
    plume::RenderBlendDesc blend = plume::RenderBlendDesc::Copy();
    blend.renderTargetWriteMask = plane_blend.write_mask;
    if (plane_blend.zero) {
      blend.blendEnabled = true;
      blend.srcBlend = plume::RenderBlend::ZERO;
      blend.dstBlend = plume::RenderBlend::ZERO;
      blend.blendOp = plume::RenderBlendOperation::ADD;
      blend.srcBlendAlpha = plume::RenderBlend::ZERO;
      blend.dstBlendAlpha = plume::RenderBlend::ZERO;
      blend.blendOpAlpha = plume::RenderBlendOperation::ADD;
    }
    key.color_format[slot] = uint32_t(GBuffer::FormatOf(gbuffer::Plane(p)));
    key.blend[slot] = PackBlend(blend);
    ++slot;
  }
  key.color_count = slot;
  if (decision.variant != 0) {
    key.ps_variant = decision.variant;
    if (chain::FeaturesOf(chosen.vs_word) != 0) {
      key.vs_variant = chosen.vs_word;  // the vertex stage the draw is paired with: the day stage's export (above), or one a pixel word needs (none today)
    }
  } else if (forward_dropped) {
    key.ps_variant = dropped_word;  // a blend that masks the planes: the pass lights the surface under it, so the draw is its shader without the forward headlight
  }
  d.gbuffer_attached = true;
  d.gbuffer_variant = decision.variant;
  d.gbuffer_planes = gbuffer::PlaneCount(plan.attached);
  d.gbuffer_mode = decision.mode;
  d.gbuffer_zero_planes = decision.zero_planes;
  return key;
}

bool Scene::FillGBufferCamera(gbuffer::GBufferConstants* block, const PreparedDraw& d) const {
  // The camera of the frame before (the anchor's constants, read by the G-buffer itself: GBuffer::OnAnchor, with or without a temporal upscaler) when this frame follows it
  // directly: the view ray and the rotation the derivative normal reads (gbuffer_types.h GBufferConstants). One frame late: a fast pan turns the world normal a degree or two at
  // most, a camera cut shows for one frame.
  // CHECK: that the anchor's c12-c14 rows are the view inverse's right, up and minus forward as ExtractCamera takes them, and that a frame late is close enough for the derivative normal.
  const gbuffer::CameraAxes* camera = gbuffer_ ? gbuffer_->camera(MsaaSampleCount(d.state.msaa)) : nullptr;
  if (!camera || camera->width == 0 || camera->height == 0) {
    return false;
  }
  // SV_Position is in the host pixels of the target: the guest's frame at the draw's scale.
  const float width = float(d.scale.Edge(camera->width));
  const float height = float(d.scale.Edge(camera->height));
  // The axes are the rows of the game's view inverse; whether they are a rotation of the view space the shaders assume depends on the world's handedness (MakeCameraRows).
  return gbuffer::MakeCameraRows(camera->right, camera->up, camera->forward, camera->tan_half_x, camera->tan_half_y, width, height, block->view_ray, block->camera_to_world);
}

ui_sharp::Context Scene::UiSharpContext(const DrawView& view, const XenosState& state) const {
  if (ui_phase_) {
    return ui_sharp::Context::kPhase;
  }
  // Before the marker (or in a frame that has none) only the Flash player's draws can be UI: they are inline, and only into an 8-bit
  // colour target. The scene's own draws go into float targets, and the 3D pieces of the UI are after the marker.
  const DrawRecord& r = view.record();
  const ColorTargetState& color = state.color[0];
  if (r.kind != DrawKind::kInline || !color.bound ||
      (color.format != xe::ColorRenderTargetFormat::k_8_8_8_8 && color.format != xe::ColorRenderTargetFormat::k_8_8_8_8_GAMMA)) {
    return ui_sharp::Context::kNone;
  }
  // A frame that has no scene (loading, the title, the menus with no 3D view) and the one before it had none either: no marker will come.
  if (!last_frame_had_scene_) {
    return ui_sharp::Context::kNoScene;
  }
  // One of the menus' render-to-texture views (side_view_ui_map.cpp): drawn before the marker, shown as a bitmap after it.
  if (side_views::Classify(ColorEdramKey(state, 0), r.target_size_bits) == SideView::kUiMap) {
    return ui_sharp::Context::kMovie;
  }
  return ui_sharp::Context::kNone;
}

uint32_t Scene::UiSharpDraw(const DrawView& view, const XenosState& state, PreparedDraw& d, Scale scale) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kUiSharp);
  const double strength = ui_sharp::Strength();
  const bool census = ui_sharp::CensusOn();
  if (strength <= 0.0 && !census) {
    return 0;
  }
  ui_sharp::DrawFacts facts;
  facts.context = UiSharpContext(view, state);
  if (facts.context == ui_sharp::Context::kNone) {
    return 0;
  }
  const ColorTargetState& color = state.color[0];
  facts.eight_bit_colour = color.bound && (color.format == xe::ColorRenderTargetFormat::k_8_8_8_8 ||
                                           color.format == xe::ColorRenderTargetFormat::k_8_8_8_8_GAMMA);
  facts.target_scale = float(scale.value());
  facts.has_variant = d.ps && d.ps->HasWord(ShaderStore::kUiSharpVariant);
  facts.has_alpha_variant = d.ps && d.ps->HasWord(ShaderStore::kUiSharpAlphaVariant);
  facts.ps_variant = d.key.ps_variant;
  // What the draw reads: every fetch the pixel shader makes. The helper sharpens only the slots that are linearly filtered 2D colour bitmaps
  // (a depth fetch is point filtered, an environment map is 16 bit float: the same draw has them beside its bitmap); the others stay the game's.
  struct Read {
    TextureFetch fetch;
    xe::TextureFetch raw;
    uint32_t slot = 0;
    bool bitmap = false;
  };
  Read reads[32];
  uint32_t read_count = 0;
  const uint32_t fetch_mask = d.ps ? d.ps->texture_fetch_mask : 0u;
  for (uint32_t mask = fetch_mask; mask != 0; mask &= mask - 1) {
    const uint32_t slot = uint32_t(std::countr_zero(mask));
    uint32_t dwords[6];
    view.FetchGroup(slot, dwords);
    Read& read = reads[read_count++];
    read.fetch = ReadTextureFetch(dwords);
    std::memcpy(&read.raw, dwords, sizeof(read.raw));
    read.slot = slot;
    if (!read.fetch.is_texture) {
      continue;
    }
    read.bitmap = slot < ui_sharp::kMaskSlots &&
                  ui_sharp::IsBitmapFetch(read.fetch.is_texture,
                                          read.fetch.key.dimension == uint8_t(xe::DataDimension::k2DOrStacked) && !read.fetch.key.stacked,
                                          read.raw.mag_filter == xe::TextureFilter::kLinear, read.fetch.key.format);
    if (read.bitmap) {
      facts.bitmap_slots |= 1u << slot;
    }
  }
  const ui_sharp::Decision decision = ui_sharp::Decide(facts);
  const bool take = strength > 0.0 && decision.taken();
  if (census) {
    for (uint32_t i = 0; i < read_count; ++i) {
      const Read& read = reads[i];
      if (!read.fetch.is_texture) {
        continue;
      }
      ui_sharp::CensusSample sample;
      sample.ps = view.record().ps_identity;
      const std::string described = read.fetch.key.Describe();
      sample.format = described.substr(0, described.find(' '));
      sample.width = read.fetch.key.width;
      sample.height = read.fetch.key.height;
      sample.levels = read.fetch.key.levels();
      sample.base_page = read.fetch.key.base_page ? read.fetch.key.base_page : read.fetch.key.mip_page;
      texture_names::Name name;
      if (texture_names::Lookup(sample.base_page, &name)) {
        sample.name = name.texture;
        sample.dictionary = name.dictionary;
      }
      sample.mag_filter = uint8_t(read.raw.mag_filter);
      sample.min_filter = uint8_t(read.raw.min_filter);
      sample.mip_filter = uint8_t(read.raw.mip_filter);
      sample.clamp_x = uint8_t(read.raw.clamp_x);
      sample.clamp_y = uint8_t(read.raw.clamp_y);
      sample.aniso = uint8_t(read.raw.aniso_filter);
      sample.lod_bias = int32_t(read.raw.lod_bias);
      sample.target_scale = facts.target_scale;
      sample.target_format = uint32_t(color.format);
      sample.slot = read.slot;
      sample.bitmap = read.bitmap;
      sample.ps_variant = d.key.ps_variant;
      sample.context = facts.context;
      sample.why = decision.why;
      sample.took_variant = take;
      ui_sharp_census_.Note(sample);
    }
  }
  if (!take) {
    return 0;
  }
  d.ui_sharp_slots = facts.bitmap_slots;
  return decision.alpha_test ? ShaderStore::kUiSharpAlphaVariant : ShaderStore::kUiSharpVariant;
}

uint32_t Scene::NoteEdramAccess(const PreparedDraw& d, const DrawRecord& r,
                                EdramTargets::Target* const* colors, EdramTargets::Target* depth,
                                const plume::RenderRect& scissor) {
  if (!edram_->aliasing()) {
    return EdramTargets::kNoCheck;
  }
  EdramNoteKey key;
  for (uint32_t i = 0; i < d.key.color_count; ++i) {
    key.targets[i] = colors[i];
  }
  key.targets[4] = depth;
  key.scissor[0] = scissor.left;
  key.scissor[1] = scissor.top;
  key.scissor[2] = scissor.right;
  key.scissor[3] = scissor.bottom;
  key.pipeline = d.pipeline;
  key.primitive = r.primitive;
  key.count = r.count;
  key.kills = r.flags & kDrawPsKills;
  key.aa_mask = d.state.aa_mask;
  key.color_control = d.state.color_control.value;
  key.serial = edram_->serial();
  if (key == last_edram_note_) {
    return EdramTargets::kNoCheck;
  }
  const uint32_t check = NoteEdramTargets(d, r, colors, depth, scissor);
  key.serial = edram_->serial();
  last_edram_note_ = key;
  return check;
}

uint32_t Scene::NoteEdramTargets(const PreparedDraw& d, const DrawRecord& r,
                                 EdramTargets::Target* const* colors,
                                 EdramTargets::Target* depth, const plume::RenderRect& scissor) {
  using Access = EdramTargets::Access;
  const XenosState& s = d.state;
  const xreg::RB_DEPTHCONTROL& dc = s.depth_control;
  // The depth target's aspects: untouched, read (a test) or written. Which
  // writes take their aspect needs the rest of the draw, worked out only when
  // the tile map has something to say.
  Access depth_main = Access::kNone;
  Access depth_stencil = Access::kNone;
  if (depth) {
    if (dc.z_enable) {
      depth_main = dc.z_write_enable ? Access::kDepend : Access::kRead;
    }
    if (dc.stencil_enable) {
      depth_stencil = StencilWrites(s) ? Access::kDepend : Access::kRead;
    }
  }
  bool settled = true;
  for (uint32_t i = 0; i < d.key.color_count && settled; ++i) {
    settled = edram_->Settled(*colors[i], scissor, EdramTargets::kMain, false) &&
              edram_->Settled(*colors[i], scissor, EdramTargets::kStencil, false);
  }
  // With colour outputs, a depth or stencil test of inherited bytes decides
  // what they get, every time (reach): only the clean case is skipped.
  const bool outputs = d.key.color_count != 0;
  const auto depth_settled = [&](EdramTargets::Aspect aspect, Access a) {
    return a == Access::kNone ||
           (outputs ? edram_->SettledClean(*depth, scissor, aspect)
                    : edram_->Settled(*depth, scissor, aspect, a == Access::kRead));
  };
  if (settled && depth) {
    settled = depth_settled(EdramTargets::kMain, depth_main) &&
              depth_settled(EdramTargets::kStencil, depth_stencil);
  }
  if (settled) {
    return EdramTargets::kNoCheck;
  }
  // A draw that may take tiles on the strength of its extent gets a coverage
  // check when the checks are on; with none left this frame it is noted as
  // depending on them. With the checks off its takes go unchecked.
  bool covers = TakeCandidate(s, r, MsaaSampleCount(s.msaa));
  uint32_t check = EdramTargets::kNoCheck;
  if (covers && edram_->coverage_queries()) {
    check = edram_->ReserveCoverageCheck();
    covers = check != EdramTargets::kNoCheck;
  }
  EdramEvent event;
  event.check = check;
  event.kind = EdramEvent::Kind::kDraw;
  event.draw_kind = DrawKindName(r.kind);
  event.primitive = PrimitiveName(r.primitive);
  event.count = r.count;
  event.blend = s.color[0].blend.value;
  event.write_mask = s.color[0].write_mask;
  event.depth_control = dc.value;
  event.color_control = s.color_control.value;
  event.stencil = s.stencil.value;
  event.stencil_bf = s.stencil_bf.value;
  event.aa_mask = s.aa_mask;
  event.scissor = scissor;
  event.vs = r.vs_identity;
  event.ps = r.ps_identity;
  edram_->DescribeCoverageCheck(check, event);
  for (uint32_t i = 0; i < d.key.color_count; ++i) {
    // A colour write writes the whole word: both aspects alike.
    const ColorTargetState& c = s.color[i];
    const uint32_t channels = (1u << xe::GetColorRenderTargetFormatComponentCount(c.format)) - 1;
    const Access a = covers && BlendIgnoresDestination(c.blend) &&
                             (c.write_mask & channels) == channels
                         ? Access::kTake
                         : Access::kDepend;
    EdramTargets::Accesses access;
    access.aspect[EdramTargets::kMain] = a;
    access.aspect[EdramTargets::kStencil] = a;
    if (!edram_->Settled(*colors[i], scissor, access)) {
      edram_->Note(*colors[i], scissor, access, event);
    }
  }
  if (depth && (depth_main != Access::kNone || depth_stencil != Access::kNone)) {
    if (depth_main == Access::kDepend && covers && dc.zfunc == xe::CompareFunction::kAlways) {
      depth_main = Access::kTake;
    }
    if (depth_stencil == Access::kDepend && covers && StencilReplacesAll(s)) {
      depth_stencil = Access::kTake;
    }
    EdramTargets::Accesses access;
    access.aspect[EdramTargets::kMain] = depth_main;
    access.aspect[EdramTargets::kStencil] = depth_stencil;
    if (outputs ? !edram_->SettledClean(*depth, scissor, access)
                : !edram_->Settled(*depth, scissor, access)) {
      edram_->Note(*depth, scissor, access, event, colors, d.key.color_count);
    }
  }
  return check;
}

bool Scene::EdramNoteKey::operator==(const EdramNoteKey& o) const {
  for (uint32_t i = 0; i < 5; ++i) {
    if (targets[i] != o.targets[i]) {
      return false;
    }
  }
  for (uint32_t i = 0; i < 4; ++i) {
    if (scissor[i] != o.scissor[i]) {
      return false;
    }
  }
  return pipeline == o.pipeline && primitive == o.primitive && count == o.count &&
         kills == o.kills && aa_mask == o.aa_mask && color_control == o.color_control &&
         serial == o.serial;
}

void Scene::CountSkip(Skip skip, const DrawRecord& r, const std::string& detail) {
  ++window_.skips[size_t(skip)];
  if (occlusion_) {
    // A draw left out inside a guest occlusion query: the count would be too low.
    occlusion_->NoteLostDraw();
  }
  uint32_t& logged = skip_logged_[size_t(skip)];
  if (skip == Skip::kPipelinePending) {
    return;  // expected and repaired by the next frame: counted, not logged
  }
  if (logged < 4) {
    ++logged;
    REXLOG_ERROR("[gpu] scene: draw not drawn -- {}{}{} ({} {}, count {}, VS {:016X}, PS "
                 "{:016X}){}",
                 SkipName(uint32_t(skip)), detail.empty() ? "" : ": ", detail,
                 DrawKindName(r.kind), PrimitiveName(r.primitive), r.count, r.vs_identity,
                 r.ps_identity, logged == 4 ? " (further ones counted, not logged)" : "");
  }
}

// ---------------------------------------------------------------------------
// Clears, resolves, and tiling.
// ---------------------------------------------------------------------------

Scene::Skip Scene::Record(PreparedDraw& d, const DrawRecord& r, plume::RenderCommandList* list,
                          bool* no_effect, std::string* detail) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kRecord);
  const XenosState& s = d.state;
  if (mirror_view_ && mirror_view_->redirecting()) {
    return RecordMirrorDraw(d, r, list, no_effect, detail);  // the rear view mirror's phase: the view's framebuffer, not the main target (mirror_view.h)
  }
  const cpu_timing::Scope view_time(cpu_timing::Enabled() ?
      SideViewTiming(d.state, r.target_size_bits) : cpu_timing::Section::kCount);
  cpu_timing::Scope target_time(cpu_timing::Section::kTargets);
  // D3D's effective window scissor bounds every pixel the draw can touch.
  const uint32_t scissor_br_x = s.scissor_br & 0x7FFFu;
  const uint32_t scissor_br_y = (s.scissor_br >> 16) & 0x7FFFu;
  const uint32_t scissor_tl_x = s.scissor_tl & 0x7FFFu;
  const uint32_t scissor_tl_y = (s.scissor_tl >> 16) & 0x7FFFu;
  if (scissor_br_x <= scissor_tl_x || scissor_br_y <= scissor_tl_y) {
    *no_effect = true;
    return Skip::kCount;
  }
  EdramTargets::Target* colors[kColorTargetCount] = {};
  EdramTargets::Target* depth = nullptr;
  const uint32_t pitch = s.surface_pitch;
  // The draw's EDRAM identities.
  EdramKey color_keys[kColorTargetCount];
  for (uint32_t i = 0; i < d.key.color_count; ++i) {
    color_keys[i] = ColorEdramKey(s, i);
  }
  const bool has_depth = d.key.depth_format != 0;
  EdramKey depth_key;
  if (has_depth) {
    depth_key = DepthKey(d);
  }
  // The last draw's targets, while nothing they rest on changed.
  const TargetsMemo& memo = targets_memo_;
  bool memo_hit = memo.serial != 0 && memo.serial == edram_->change_serial() &&
                  memo.color_count == d.key.color_count && memo.has_depth == has_depth &&
                  scissor_br_y <= memo.height && (!has_depth || memo.depth_key == depth_key) &&
                  memo.gbuffer_generation == (d.gbuffer_attached ? gbuffer_->generation() : 0u);
  for (uint32_t i = 0; i < d.key.color_count && memo_hit; ++i) {
    memo_hit = memo.color_keys[i] == color_keys[i];
  }
  plume::RenderFramebuffer* framebuffer = nullptr;
  ++memo_tries_[size_t(Memo::kTargets)];
  if (memo_hit) {
    ++memo_hits_[size_t(Memo::kTargets)];
    for (uint32_t i = 0; i < d.key.color_count; ++i) {
      colors[i] = memo.colors[i];
    }
    depth = memo.depth;
    framebuffer = memo.framebuffer;
  } else {
    // A target that has to grow copies its contents first, outside a render pass.
    for (uint32_t i = 0; i < d.key.color_count; ++i) {
      const EdramKey& key = color_keys[i];
      const EdramTargets::Target* existing = edram_->Find(key);
      if ((!existing || existing->height < scissor_br_y) && bound_.framebuffer) {
        list->setFramebuffer(nullptr);
        bound_.framebuffer = nullptr;
      }
      bool unset = false;
      colors[i] = edram_->Get(key, scissor_br_y, d.scale, r.target_size_bits, list, &unset);
      if (unset) {
        bound_.framebuffer = nullptr;
      }
      if (!colors[i]) {
        *detail = std::format("colour {} format {} at tile {}", i, key.format, key.base_tiles);
        return Skip::kTarget;
      }
    }
    if (has_depth) {
      const EdramTargets::Target* existing = edram_->Find(depth_key);
      if ((!existing || existing->height < scissor_br_y) && bound_.framebuffer) {
        list->setFramebuffer(nullptr);
        bound_.framebuffer = nullptr;
      }
      bool unset = false;
      depth = edram_->Get(depth_key, scissor_br_y, d.scale, r.target_size_bits, list, &unset);
      if (unset) {
        bound_.framebuffer = nullptr;
      }
      if (!depth) {
        *detail = std::format("depth format {} at tile {}", depth_key.format,
                              depth_key.base_tiles);
        return Skip::kTarget;
      }
    }
  }
  const uint32_t coverage_check =
      NoteEdramAccess(d, r, colors, depth,
                      plume::RenderRect(int32_t(scissor_tl_x), int32_t(scissor_tl_y),
                                        int32_t(scissor_br_x), int32_t(scissor_br_y)));

  // The targets' scale: one for all of them -- a draw makes its targets at its
  // first one's (DrawScale, which made the viewport) -- and the declared size of
  // the surface binding that first one checked against it (EdramTargets::
  // NoteDeclaredScale: an identity used at two scales is reported).
  EdramTargets::Target* const first_target = d.key.color_count ? colors[0] : depth;
  if (first_target) {
    edram_->NoteDeclaredScale(*first_target, r.target_size_bits);
  }
  const Scale target_scale =
      d.key.color_count ? colors[0]->scale : (depth ? depth->scale : Scale{});
  bool scales_agree = !depth || depth->scale == target_scale;
  for (uint32_t i = 0; i < d.key.color_count; ++i) {
    scales_agree &= colors[i]->scale == target_scale;
  }
  if (!scales_agree) {
    // Log every colour target and its scale for a draw with incompatible target scales.
    // A secondary colour target can disagree even when colour 0 and depth match.
    //
    std::string all;
    for (uint32_t i = 0; i < d.key.color_count; ++i) {
      all += std::format("{}{} at {}x", all.empty() ? "" : ", ", DescribeEdramKey(colors[i]->key),
                         colors[i]->scale);
    }
    *detail = std::format("targets of different resolution scales (pitch {}): {}, {}", pitch, all,
                          depth ? std::format("{} at {}x", DescribeEdramKey(depth->key), depth->scale)
                                : std::string("no depth"));
    return Skip::kTarget;
  }
  // And one sample count on the host, the one the pipeline was made for: a
  // framebuffer cannot mix them (the rule gives colour and depth of a
  // screen image the same).
  bool samples_agree = !depth || depth->host_samples == d.key.sample_count;
  for (uint32_t i = 0; i < d.key.color_count; ++i) {
    samples_agree &= colors[i]->host_samples == d.key.sample_count;
  }
  if (!samples_agree) {
    const EdramTargets::Target* first = d.key.color_count ? colors[0] : depth;
    *detail = std::format("targets of different host samples (pitch {}): {} with {}, {} with {}, "
                          "pipeline {}",
                          pitch, DescribeEdramKey(first->key), first->host_samples,
                          depth ? DescribeEdramKey(depth->key) : std::string("no depth"),
                          depth ? depth->host_samples : 0u, d.key.sample_count);
    return Skip::kTarget;
  }
  // The draw is recorded: its targets were drawn into in this frame.
  for (uint32_t i = 0; i < d.key.color_count; ++i) {
    EdramTargets::NoteDrawn(*colors[i], frame_serial_);
  }
  if (depth) {
    EdramTargets::NoteDrawn(*depth, frame_serial_);
  }
  // Layouts (a barrier closes an open render pass on Vulkan; Plume reopens it).
  uint32_t target_height = EdramTargets::kMaxExtent;
  for (uint32_t i = 0; i < d.key.color_count; ++i) {
    if (colors[i]->layout != plume::RenderTextureLayout::COLOR_WRITE) {
      edram_->Transition(list, *colors[i], plume::RenderTextureLayout::COLOR_WRITE);
    }
    target_height = std::min(target_height, colors[i]->height);
  }
  if (depth) {
    if (depth->layout != plume::RenderTextureLayout::DEPTH_WRITE) {
      edram_->Transition(list, *depth, plume::RenderTextureLayout::DEPTH_WRITE);
    }
    target_height = std::min(target_height, depth->height);
  }
  // The G-buffer's planes (gbuffer.h) after the colour target: made, cleared and moved to the attachment layout here, before the framebuffer is bound.
  GBuffer::Sidecar sidecar;
  if (d.gbuffer_attached) {
    if (!gbuffer_->Attach(list, *colors[0], &sidecar)) {
      *detail = "the G-buffer's sidecar could not be made";
      return Skip::kTarget;
    }
    if (sidecar.count != d.gbuffer_planes) {
      // The pipeline was made for another number of planes than the images the frame has (the plan changed between the key and this draw): never bound.
      *detail = std::format("the G-buffer has {} plane images, the draw's pipeline {}", sidecar.count, d.gbuffer_planes);
      return Skip::kTarget;
    }
    if (!memo_hit || memo.gbuffer_generation != sidecar.generation) {
      framebuffer = nullptr;  // the sidecar was made again by this draw: the memo's framebuffer has the old one
    }
    if (gbuffer_->TakeFramebufferDirty()) {
      bound_.framebuffer = nullptr;  // a clear of the planes left their own framebuffer bound: BindFramebuffer below binds this draw's
    }
  }
  if (!framebuffer) {
    framebuffer = edram_->Framebuffer(colors, d.key.color_count, depth, sidecar.textures, sidecar.count, sidecar.generation);
    if (!framebuffer) {
      return Skip::kFramebuffer;
    }
    TargetsMemo& m = targets_memo_;
    m.serial = edram_->change_serial();
    m.gbuffer_generation = sidecar.count != 0 ? sidecar.generation : 0u;
    m.color_count = d.key.color_count;
    for (uint32_t i = 0; i < d.key.color_count; ++i) {
      m.color_keys[i] = color_keys[i];
      m.colors[i] = colors[i];
    }
    m.has_depth = has_depth;
    m.depth_key = depth_key;
    m.depth = depth;
    m.height = target_height;
    m.framebuffer = framebuffer;
  }
  if (pass_timing_ && pass_timing_->records_labels()) {
    const bool sun_depth = depth && depth->side_view == SideView::kShadow && d.key.color_count == 0;
    const bool collector = d.ps &&
        (d.ps->features & ShaderStore::FeatureBit(larecomp::shaderpack::kFeatureShadowFilter)) != 0;
    const uint8_t shadow_pass = sun_depth && cascade_schedule::TileBit(r.sun_cascade) ? r.sun_cascade :
                                collector ? 5 : 0;
    if (marked_framebuffer_ != framebuffer || marked_shadow_pass_ != shadow_pass) {
      if (shadow_pass == 5) {
        pass_timing_->Mark(list, "sun shadow collector");
      } else if (shadow_pass != 0) {
        pass_timing_->Mark(list, cascade_schedule::kDrawLabels[shadow_pass - 1]);
      } else {
        pass_timing_->Mark(list, PassLabel(colors, d.key.color_count, depth));
      }
      marked_shadow_pass_ = shadow_pass;
      marked_framebuffer_ = framebuffer;
    }
  }
  if (target_census_.active()) {
    target_census_.OnDraw(PassLabel(colors, d.key.color_count, depth), r.ps_identity);
  }
  // The frame's last colour target and the guest rectangle its draws covered
  // since it became the last: where the scene is composed.
  EdramTargets::Target* const color0 = d.key.color_count ? colors[0] : nullptr;
  if (color0 != last_color0_) {
    last_color0_ = color0;
    last_color0_width_ = 0;
    last_color0_height_ = 0;
  }
  last_color0_width_ = std::max(last_color0_width_, scissor_br_x);
  last_color0_height_ = std::max(last_color0_height_, scissor_br_y);
  if (composite_census_.after()) {
    composite_census_.OnDrawAfter(CompositeTarget(last_color0_), r.ps_identity);
  }
  // Copy the native mask at the game's lighting draw, including when the AO
  // passes are off. The memo is the binding prepared for this actual draw.
  if (ao_ && ao_->CaptureMaskPending() && d.ps && d.key.color_count &&
      temporal::MatchMainView(&color_keys[0], nullptr).color) {
    for (uint32_t fetches = d.ps->texture_fetch_mask; fetches && ao_->CaptureMaskPending(); fetches &= fetches - 1) {
      const uint32_t slot = uint32_t(std::countr_zero(fetches));
      const auto* binding = last_fetch_[slot];
      if (!binding || !binding->is_texture) continue;
      uint32_t words[6];
      if (fetch_memo_raw_) {
        for (uint32_t i = 0; i < 6; ++i) words[i] = LoadBe32(binding->key.bytes.data() + 4 * i);
      } else {
        std::memcpy(words, binding->key.bytes.data(), sizeof(words));
      }
      const TextureFetch fetch = ReadTextureFetch(words);
      if (!vis::IsNativeShadowMask(fetch.is_texture, fetch.image_base_page, fetch.key.format, fetch.key.width)) continue;
      BindFramebuffer(list, nullptr);
      ao_->CaptureGameMask(list, words, binding->texture);
    }
  }
  BindFramebuffer(list, framebuffer);
  Lap(Stage::kTargets);

  target_time.Stop();
  cpu_timing::Scope bindings_time(cpu_timing::Section::kDrawBindings);
  if (!bound_.layout_bound) {
    list->setGraphicsPipelineLayout(layout_->layout());
    list->setGraphicsDescriptorSet(heap_->texture_set(), 0);
    list->setGraphicsDescriptorSet(heap_->texture_set(), 1);
    list->setGraphicsDescriptorSet(heap_->texture_set(), 2);
    list->setGraphicsDescriptorSet(heap_->sampler_set(), 3);
    bound_.layout_bound = true;
    bound_.constants_bound = false;
  }
  if (bound_.pipeline != d.pipeline) {
    list->setPipeline(d.pipeline);
    bound_.pipeline = d.pipeline;
  }
  Lap(Stage::kBindPipeline);
  const plume::RenderBufferReference constants[3] = {
      d.vs_constants.reference(), d.ps_constants.reference(), d.shared_constants.reference()};
  bool constants_changed = !bound_.constants_bound;
  for (uint32_t i = 0; i < 3 && !constants_changed; ++i) {
    constants_changed = constants[i].ref != bound_.constants[i].ref ||
                        constants[i].offset != bound_.constants[i].offset;
  }
  if (constants_changed) {
    const cpu_timing::Scope cpu_scope(cpu_timing::Section::kBindConstants);
    if (ActiveBackend() == Backend::kD3D12) {
      // Each root descriptor only when it moved.
      static constexpr uint32_t kRoots[3] = {GuestLayout::kVertexConstants,
                                             GuestLayout::kPixelConstants,
                                             GuestLayout::kSharedConstants};
      for (uint32_t i = 0; i < 3; ++i) {
        if (!bound_.constants_bound || constants[i].ref != bound_.constants[i].ref ||
            constants[i].offset != bound_.constants[i].offset) {
          list->setGraphicsRootDescriptor(constants[i], kRoots[i]);
        }
      }
    } else {
      // The addresses the upload ring read once per chunk.
      const uint64_t addresses[3] = {d.vs_constants.device_address,
                                     d.ps_constants.device_address,
                                     d.shared_constants.device_address};
      list->setGraphicsPushConstants(0, addresses, 0, sizeof(addresses));
    }
    for (uint32_t i = 0; i < 3; ++i) {
      bound_.constants[i] = constants[i];
    }
    bound_.constants_bound = true;
  }
  Lap(Stage::kBindConstants);
  // Only what differs from the list's state.
  if (!bound_.viewport_bound || !SameViewport(bound_.viewport, d.viewport.viewport)) {
    list->setViewports(&d.viewport.viewport, 1);
    bound_.viewport = d.viewport.viewport;
    bound_.viewport_bound = true;
  }
  plume::RenderRect scissor = ComputeScissor(s, target_height, target_scale);
  if (d.ui_clip < 1.0f) {
    scissor = d.ui_vertical
                  ? SqueezeScissorY(scissor, target_scale.Edge(d.ui_screen_height), d.ui_clip, d.ui_shift)
                  : SqueezeScissorX(scissor, target_scale.Edge(pitch), d.ui_clip, d.ui_shift);
  }
  if (d.ui_hidden) {
    scissor.right = scissor.left;  // an empty scissor: the draw puts nothing on the screen (UiSqueezeOf)
    scissor.bottom = scissor.top;
  }
  d.scissor = scissor;
  if (larecomp::vinyl_trace::Enabled() && d.key.color_count == 1 &&
      colors[0] && (colors[0]->key.pitch == 1040 || colors[0]->key.pitch == 1024)) {
    REXLOG_INFO(
        "[vinyl-gpu] fs={} gf={} t={} draw-target {} pitch={} target_wh={}x{} height={} "
        "scale={} bits={:#x} kind={} prim={} count={} vs={:016x} ps={:016x} "
        "viewport=({:.1f},{:.1f},{:.1f},{:.1f}) scissor=({},{})-({},{})",
        frame_serial_, larecomp::vinyl_trace::g_guest_frame.load(std::memory_order_relaxed),
        larecomp::vinyl_trace::NowMs(), DescribeEdramKey(colors[0]->key),
        colors[0]->key.pitch, colors[0]->width, colors[0]->height, colors[0]->height,
        colors[0]->scale, r.target_size_bits, uint32_t(r.kind), uint32_t(r.primitive), r.count,
        r.vs_identity, r.ps_identity, d.viewport.viewport.x, d.viewport.viewport.y,
        d.viewport.viewport.width, d.viewport.viewport.height, scissor.left, scissor.top,
        scissor.right, scissor.bottom);
  }
  if (!bound_.scissor_bound || !SameRect(bound_.scissor, scissor)) {
    list->setScissors(&scissor, 1);
    bound_.scissor = scissor;
    bound_.scissor_bound = true;
  }
  if (pipelines_->dynamic_depth_bias() &&
      (!bound_.depth_bias_bound || !(bound_.depth_bias == d.bias))) {
    list->setDepthBias(float(d.bias.constant), 0.0f, d.bias.slope);
    bound_.depth_bias = d.bias;
    bound_.depth_bias_bound = true;
  }
  // The stencil reference is the list's, not the pipeline's: the guest's when the draw uses the stencil, the list's own (or 0 on a new list) when it does not.
  uint32_t stencil_reference = 0;
  if (bound_.stencil_reference.Need((d.key.stencil & 1u) != 0, d.state.stencil.stencilref, &stencil_reference)) {
    list->setStencilReference(stencil_reference);
  }
  Lap(Stage::kBindState);
  const DrawGeometry& g = d.geometry;
  if (g.slot_count &&
      !SameVertexBuffers(bound_.vertex_slot_count, bound_.vertex_views.data(),
                         bound_.vertex_slots.data(), g, d.input_layout->slots.data())) {
    list->setVertexBuffers(0, g.vertex_views.data(), g.slot_count,
                           d.input_layout->slots.data());
    bound_.vertex_slot_count = g.slot_count;
    for (uint32_t i = 0; i < g.slot_count; ++i) {
      bound_.vertex_views[i] = g.vertex_views[i];
      bound_.vertex_slots[i] = d.input_layout->slots[i];
    }
  }
  if (coverage_check != EdramTargets::kNoCheck) {
    // Every host sample of the scissor the host draws in.
    const int64_t width = std::min(scissor.right, int32_t(pitch)) - scissor.left;
    const int64_t height = scissor.bottom - scissor.top;
    edram_->BeginCoverageCheck(list, coverage_check,
                               uint64_t(std::max<int64_t>(width, 0) *
                                        std::max<int64_t>(height, 0) * d.key.sample_count));
  }
  // A draw inside a guest occlusion query is counted by a host query of its own, around
  // the draw: the count the game is told is the sum of its draws', in guest samples (host
  // samples per guest sample and the resolution scale squared divided out). A host
  // query never nests with the coverage check's.
  // CHECK: that this is the console's count. The fork's runs on its own renderer read
  // about 4,000 to 6,600 samples at the title scene and with the sun in open sky (the game
  // clamps the ratio over 1,250 at 1), with the same count at 1x and 2x after dividing by
  // the scale squared; the samples-per-guest-sample factor (a host target with fewer
  // samples than the guest's) is the one part the fork did not have. Also unverified: that
  // the host depth target holds the scene's depth when the sun's draws test against it.
  uint32_t occlusion_query = GuestOcclusion::kNoQuery;
  if (occlusion_ && occlusion_->query_open()) {
    const double scale = double(target_scale.value());
    occlusion_query = occlusion_->BeginDraw(
        list, slot_,
        double(MsaaSampleCount(s.msaa)) / double(std::max(d.key.sample_count, 1u)) /
            (scale * scale),
        coverage_check == EdramTargets::kNoCheck);
  }
  const bool time_tone_map = pass_timing_ && pass_timing_->enabled() && r.ps_identity == temporal::kToneMapPs;
  if (time_tone_map) pass_timing_->Mark(list, "tone map");
  if (g.indexed) {
    if (!bound_.index_bound || !SameIndexBuffer(bound_.index_view, g.index_view)) {
      list->setIndexBuffer(&g.index_view);
      bound_.index_view = g.index_view;
      bound_.index_bound = true;
    }
    Lap(Stage::kBindStreams);
    bindings_time.Stop();
    list->drawIndexedInstanced(g.count, 1, g.first, g.base_vertex, 0);
  } else {
    Lap(Stage::kBindStreams);
    bindings_time.Stop();
    list->drawInstanced(g.count, 1, g.first, 0);
  }
  if (time_tone_map) pass_timing_->Mark(list, PassLabel(colors, d.key.color_count, depth));
  if (gbuffer_ && d.gbuffer_mode == gbuffer::PlaneMode::kWrite && gbuffer::IsPauseWorld(MsaaSampleCount(s.msaa), view_context::Current())) {
    gbuffer_->NotePauseWrite();
  }
  if (occlusion_query != GuestOcclusion::kNoQuery) {
    occlusion_->EndDraw(list, occlusion_query);
  }
  if (coverage_check != EdramTargets::kNoCheck) {
    edram_->EndCoverageCheck(list, coverage_check);
  }
  Lap(Stage::kDraw);
  return Skip::kCount;
}

// ---------------------------------------------------------------------------
// the rear view mirror's phase (mirror_view.h)
// ---------------------------------------------------------------------------

void Scene::OnMirrorMarker(uint32_t bucket, uint32_t tag, plume::RenderCommandList* list) {
  if (!mirror_view_) {
    return;
  }
  if (mirror_view::IsBeginMarker(bucket)) {
    // The rectangle is the one the guest published (TickRearView) before the phase ran.
    if (mirror_view_->BeginPhase(mirror_draws::Current(), mirror_view::UnpackPhaseField(tag), bucket == mirror_view::kMarkerBegin) && list) {
      // The phase's draws leave the main pass: nothing the frame has bound is the view's.
      if (bound_.framebuffer) {
        list->setFramebuffer(nullptr);
        bound_.framebuffer = nullptr;
      }
      marked_framebuffer_ = nullptr;
    }
  } else if (bucket == mirror_view::kMarkerEnd) {
    if (mirror_view_->EndPhase(list)) {
      // The view's resolve bound its own layout, pipeline, viewport and scissor and left no framebuffer: the next draw binds everything again, the main target's pass starts anew.
      ResetListState();
      marked_framebuffer_ = nullptr;
      if (mirror_overlay_ && car_frame_) {
        // The camera this fresh picture was drawn from and the field of THAT phase's camera (the begin's tag, MirrorView::PictureField): a held picture's lookup needs both (mirror_overlay.h).
        float field_h = 0.0f;
        float field_v = 0.0f;
        const bool field_known = mirror_view_->PictureField(&field_h, &field_v);
        mirror_overlay_->NoteViewDrawn(car_frame_->Current(), frame_serial_, field_known, field_h, field_v, tag);
      }
    }
  }
}

void Scene::OnEnvMarker(uint32_t bucket, uint32_t renderer, const env_hold::Eye& eye, plume::RenderCommandList* list) {
  if (bucket != env_hold::kEnd) {
    sample_env_light_ = larecomp::settings::mcla_gpu_env_hold.Get();
    if (bucket == env_hold::kHeld) ++window_.env_held;
    else ++window_.env_drawn;
    if (list && pass_timing_ && pass_timing_->enabled()) {
      BindFramebuffer(list, nullptr);
      marked_framebuffer_ = nullptr;
      pass_timing_->Mark(list, bucket == env_hold::kHeld ? "env map held" : "env map drawn");
    }
  }
  if (bucket == env_hold::kDrawn) {
    if (ssr_) ssr_->InvalidateEnvCapture();
    return;
  }

  const bool refreshed = bucket == env_hold::kEnd;
  const ResolveCache::EnvProducts products = list && resolve_ && edram_
      ? resolve_->CheckEnvProducts(edram_->side_scales()[SideView::kEnv], refreshed)
      : ResolveCache::EnvProducts{};
  if (ssr_) ssr_->NoteEnvCapture(renderer, products.map_write, refreshed, eye);
  if (!products.ready_to_hold) {
    const uint32_t previous = env_hold::g_ready_renderer.exchange(0, std::memory_order_acq_rel);
    ++window_.env_incomplete;
    if (!refreshed && previous != 0) {
      REXLOG_WARN("[gpu] env map hold lost a resolved product; requesting a refresh");
    }
  } else if (refreshed) {
    env_hold::g_ready_renderer.store(renderer, std::memory_order_release);
    env_hold::g_scene_refresh.Complete(eye.refresh, [&] {
      uint64_t resets = 0;
      if (car_refl_) {
        car_refl_->ResetPresetHistory();
        resets |= env_hold::kCarReflection;
      }
      if (ssr_) {
        ssr_->ResetPresetHistory();
        resets |= env_hold::kSsr;
      }
      REXLOG_INFO("[gpu] scene environment refresh {} at frame {}: car reflection history reset={}, SSR history reset={}",
                  eye.refresh, frame_serial_, bool(resets & env_hold::kCarReflection), bool(resets & env_hold::kSsr));
      return resets;
    });
  }
}

Scene::Skip Scene::RecordMirrorDraw(PreparedDraw& d, const DrawRecord& r, plume::RenderCommandList* list, bool* no_effect, std::string* detail) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kMirrorRecord);
  (void)r;
  const XenosState& s = d.state;
  // Where the draw goes: only a draw of one colour and a depth, at the formats and samples of the phase's first, fits the view's framebuffer (its pipeline was made for them). Any other is left out and
  // counted: it is never drawn into the main target, whose rectangle the stamp owns.
  mirror_view::DrawFacts facts;
  facts.color_count = d.key.color_count;
  facts.has_depth = d.key.depth_format != 0;
  facts.planes_attached = d.gbuffer_attached;
  facts.color_format = d.key.color_format[0];
  facts.depth_format = d.key.depth_format;
  facts.samples = d.key.sample_count;
  if (mirror_view_->RouteDraw(facts) != mirror_view::Route::kView) {
    mirror_view_->NoteDrop();
    *detail = std::format("mirror view: {} colour target{}, {}, format {} / depth {}, {} sample{}: not a draw the view's framebuffer takes", d.key.color_count, d.key.color_count == 1 ? "" : "s",
                          facts.has_depth ? "with depth" : "no depth", facts.color_format, facts.depth_format, facts.samples, facts.samples == 1 ? "" : "s");
    return Skip::kTarget;
  }
  // CHECK: a pixel shader of the phase that reads the pixel position (SV_Position / VPOS) sees view pixels here, not the main target's (the city and the racers should not read it).
  // The scissor first: in host pixels of the main target (the draw's scale), mapped into the view. An empty one draws nothing.
  const plume::RenderRect scissor = mirror_view_->MapScissor(ComputeScissor(s, EdramTargets::kMaxExtent, d.scale), d.scale.n);
  if (scissor.right <= scissor.left || scissor.bottom <= scissor.top) {
    *no_effect = true;
    return Skip::kCount;
  }
  const MirrorView::Target target = mirror_view_->Use(list, plume::RenderFormat(d.key.color_format[0]), plume::RenderFormat(d.key.depth_format), d.key.sample_count);
  if (!target.framebuffer) {
    mirror_view_->NoteDrop();
    *detail = "mirror view: its images could not be made";
    return Skip::kTarget;
  }
  if (target.first) {
    bound_.framebuffer = target.framebuffer;  // Use left the view's framebuffer bound after its clear
  }
  marked_framebuffer_ = target.framebuffer;  // Use wrote the pass mark
  BindFramebuffer(list, target.framebuffer);
  mirror_view_->NoteDraw();
  Lap(Stage::kTargets);

  if (!bound_.layout_bound) {
    list->setGraphicsPipelineLayout(layout_->layout());
    list->setGraphicsDescriptorSet(heap_->texture_set(), 0);
    list->setGraphicsDescriptorSet(heap_->texture_set(), 1);
    list->setGraphicsDescriptorSet(heap_->texture_set(), 2);
    list->setGraphicsDescriptorSet(heap_->sampler_set(), 3);
    bound_.layout_bound = true;
    bound_.constants_bound = false;
  }
  if (bound_.pipeline != d.pipeline) {
    list->setPipeline(d.pipeline);
    bound_.pipeline = d.pipeline;
  }
  Lap(Stage::kBindPipeline);
  const plume::RenderBufferReference constants[3] = {d.vs_constants.reference(), d.ps_constants.reference(), d.shared_constants.reference()};
  bool constants_changed = !bound_.constants_bound;
  for (uint32_t i = 0; i < 3 && !constants_changed; ++i) {
    constants_changed = constants[i].ref != bound_.constants[i].ref || constants[i].offset != bound_.constants[i].offset;
  }
  if (constants_changed) {
    if (ActiveBackend() == Backend::kD3D12) {
      static constexpr uint32_t kRoots[3] = {GuestLayout::kVertexConstants, GuestLayout::kPixelConstants, GuestLayout::kSharedConstants};
      for (uint32_t i = 0; i < 3; ++i) {
        if (!bound_.constants_bound || constants[i].ref != bound_.constants[i].ref || constants[i].offset != bound_.constants[i].offset) {
          list->setGraphicsRootDescriptor(constants[i], kRoots[i]);
        }
      }
    } else {
      const uint64_t addresses[3] = {d.vs_constants.device_address, d.ps_constants.device_address, d.shared_constants.device_address};
      list->setGraphicsPushConstants(0, addresses, 0, sizeof(addresses));
    }
    for (uint32_t i = 0; i < 3; ++i) {
      bound_.constants[i] = constants[i];
    }
    bound_.constants_bound = true;
  }
  Lap(Stage::kBindConstants);
  // The viewport the draw's vertices are taken against, in the view's pixels: the rectangle is the whole view (the draw's own NDC and depth range are kept); the scissor is what cuts.
  const plume::RenderViewport viewport = mirror_view_->MapViewport(d.viewport.viewport, d.scale.n);
  if (!bound_.viewport_bound || !SameViewport(bound_.viewport, viewport)) {
    list->setViewports(&viewport, 1);
    bound_.viewport = viewport;
    bound_.viewport_bound = true;
  }
  if (!bound_.scissor_bound || !SameRect(bound_.scissor, scissor)) {
    list->setScissors(&scissor, 1);
    bound_.scissor = scissor;
    bound_.scissor_bound = true;
  }
  if (pipelines_->dynamic_depth_bias() && (!bound_.depth_bias_bound || !(bound_.depth_bias == d.bias))) {
    list->setDepthBias(float(d.bias.constant), 0.0f, d.bias.slope);
    bound_.depth_bias = d.bias;
    bound_.depth_bias_bound = true;
  }
  // The stencil reference is the list's, not the pipeline's (stencil_ref.h): the view's draws take the guest's as Record does (the game's pipelines are all made with the dynamic reference).
  uint32_t stencil_reference = 0;
  if (bound_.stencil_reference.Need((d.key.stencil & 1u) != 0, d.state.stencil.stencilref, &stencil_reference)) {
    list->setStencilReference(stencil_reference);
  }
  Lap(Stage::kBindState);
  const DrawGeometry& g = d.geometry;
  if (g.slot_count && !SameVertexBuffers(bound_.vertex_slot_count, bound_.vertex_views.data(), bound_.vertex_slots.data(), g, d.input_layout->slots.data())) {
    list->setVertexBuffers(0, g.vertex_views.data(), g.slot_count, d.input_layout->slots.data());
    bound_.vertex_slot_count = g.slot_count;
    for (uint32_t i = 0; i < g.slot_count; ++i) {
      bound_.vertex_views[i] = g.vertex_views[i];
      bound_.vertex_slots[i] = d.input_layout->slots[i];
    }
  }
  // No coverage check, no occlusion query: the draw touches no EDRAM target, and the sun's glare asks about the main view.
  if (g.indexed) {
    if (!bound_.index_bound || !SameIndexBuffer(bound_.index_view, g.index_view)) {
      list->setIndexBuffer(&g.index_view);
      bound_.index_view = g.index_view;
      bound_.index_bound = true;
    }
    Lap(Stage::kBindStreams);
    list->drawIndexedInstanced(g.count, 1, g.first, g.base_vertex, 0);
  } else {
    Lap(Stage::kBindStreams);
    list->drawInstanced(g.count, 1, g.first, 0);
  }
  Lap(Stage::kDraw);
  return Skip::kCount;
}

void Scene::ClearMirrorView(plume::RenderCommandList* list, uint32_t flags, const float color[4], float z, uint32_t stencil, int32_t x0, int32_t y0, int32_t x1, int32_t y1, const EdramKey& color_key,
                            int32_t color_exp_bias, const EdramKey& depth_key) {
  // The formats and the host samples are the main targets' (the draws that follow have their pipelines made for them).
  const EdramTargets::Target* colour = edram_->Find(color_key);
  const EdramTargets::Target* depth = edram_->Find(depth_key);
  if (!colour || !colour->texture || !depth || !depth->texture) {
    ++window_.clears_failed;
    return;
  }
  const MirrorView::Target target = mirror_view_->Use(list, colour->format, depth->format, 1u);
  if (!target.framebuffer) {
    ++window_.clears_failed;
    return;
  }
  float value[4] = {};
  if ((flags & 1u) != 0) {
    EncodeColorClear(color_key.format, color_exp_bias, color, value);  // what the hardware stores: the colour times 2^exp_bias, in the format (as the main target's clear)
  }
  // The rectangle is the guest's, in pixels of the main target (the clear's viewport and scissor already applied): mapped into the view at a scale of 1.
  const plume::RenderRect rect = mirror_view_->MapScissor(plume::RenderRect(x0, y0, x1, y1), Scale::kDenominator);
  mirror_view_->Clear(list, (flags & 1u) != 0 ? value : nullptr, (flags & 0x10u) != 0, (flags & 0x20u) != 0, z, stencil, rect);
  bound_.framebuffer = target.framebuffer;  // Use and Clear left the view's framebuffer bound
  marked_framebuffer_ = nullptr;
  ++window_.clears_color;
}

EdramTargets::Target* Scene::MirrorCopyColour(const ResolveRecord& record, plume::RenderCommandList* list, bool* other_copy, EdramKey* key_out, bool allow_pause_view) {
  // The first copy of the main colour at the play view's samples (as the volumetric light finds its second point): colour 0, not a clear alone.
  // This copy follows the effects that wrote the main colour at the scene trigger.
  EdramKey key;
  *other_copy = true;
  if (record.flags & (kEventSurfaceUnreadable | kEventStackUnreadable)) {
    return nullptr;
  }
  if ((record.resolve_flags & 7) != 0 || (record.resolve_flags & 0x2000u) != 0) {
    return nullptr;
  }
  const RegisterWindow pre(record.state.pre, guest::kEventWindowBegin, guest::kEventWindowBytes);
  const bool bound = pre.DeviceDword(guest::kDevColorSurfaces) != 0;
  xreg::RB_SURFACE_INFO surface_info;
  surface_info.value = pre.Register(guest::reg::kRbSurfaceInfo);
  key.pitch = uint16_t(surface_info.surface_pitch);
  key.samples = uint8_t(MsaaSampleCount(surface_info.msaa_samples));
  xreg::RB_COLOR_INFO color_info;
  color_info.value = bound ? LoadBe32(record.state.surfaces[0] + 0x1C) : pre.Register(guest::reg::kRbColorInfo);
  key.base_tiles = uint16_t(color_info.color_base | (color_info.color_base_bit_11 << 11));
  key.depth = 0;
  key.format = uint8_t(FoldColorFormat(uint32_t(color_info.color_format)));
  if (temporal::MainColorSamples(key) == 0 ||
      (!allow_pause_view && temporal::ViewOfSamples(key.samples) != temporal::View::kPlay)) {
    return nullptr;  // not a copy of the game view's colour: the readers wait for the one that is
  }
  *other_copy = false;
  const EdramTargets::Target* found = edram_->Find(key);
  if (!found || !found->texture) {
    return nullptr;
  }
  bool unset = false;
  EdramTargets::Target* colour = edram_->Get(key, found->height, found->scale, 0, list, &unset);
  if (key_out) {
    *key_out = key;
  }
  return colour;
}

bool Scene::RecordMirrorStamp(const ResolveRecord& record, plume::RenderCommandList* list) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kMirrorStamp);
  bool other_copy = false;
  EdramTargets::Target* colour = MirrorCopyColour(record, list, &other_copy, nullptr);
  if (!colour) {
    if (!other_copy) {
      mirror_view_->DisarmStamp();
    }
    return false;
  }
  const mirror_view::IRect host = mirror_view::HostRectOf(mirror_draws::Current(), colour->scale.n);
  return mirror_view_->RecordStamp(list, *colour, host);
}

// The game's motion blur draws a half size layer that the tone map lays over the sharp scene by its alpha: none of it under the HUD mirror's stamp (mirror_view.h).
void Scene::KeepMirrorSharp(const PreparedDraw& d, plume::RenderCommandList* list) {
  if (!list || d.key.color_count == 0) {
    return;
  }
  const EdramKey key = ColorEdramKey(d.state, 0);
  const EdramTargets::Target* found = edram_->Find(key);
  if (!found || !found->texture) {
    return;
  }
  bool unset = false;
  EdramTargets::Target* layer = edram_->Get(key, found->height, found->scale, 0, list, &unset);
  if (layer && mirror_view_->RecordBlurCut(list, *layer, d.viewport.viewport)) {
    ResetListState();
    marked_framebuffer_ = nullptr;
  }
}

bool Scene::RecordMirrorGlass(const ResolveRecord& record, plume::RenderCommandList* list) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kMirrorOverlay);
  bool other_copy = false;
  EdramKey colour_key;
  EdramTargets::Target* colour = MirrorCopyColour(record, list, &other_copy, &colour_key);
  if (other_copy) {
    return false;  // not the game view's copy: the overlay waits for the one that is (it stays armed)
  }
  mirror_view_->DisarmOverlay();  // once a frame: the first copy of the game view's colour after the end marker is the overlay's
  // The main depth at the same samples (the identity of the draws that wrote it: temporal_identities.h), as the copy finds it; the glass's own pixels are in it.
  EdramTargets::Target* depth = nullptr;
  if (colour) {
    EdramKey depth_key;
    depth_key.base_tiles = temporal::kMainDepthBase;
    depth_key.pitch = temporal::kMainPitch;
    depth_key.depth = 1;
    depth_key.format = uint8_t(xe::DepthRenderTargetFormat::kD24FS8);
    depth_key.samples = colour_key.samples;
    const EdramTargets::Target* found = edram_->Find(depth_key);
    if (found && found->texture) {
      bool unset = false;
      depth = edram_->Get(depth_key, found->height, found->scale, 0, list, &unset);
    }
  }
  MirrorOverlay::Inputs in;
  in.frame = car_frame_ ? &car_frame_->Current() : nullptr;
  in.glass = mirror_glass_;
  in.view = mirror_view_;
  in.play_view = true;
  in.upload = upload_;
  in.slot = slot_;
  if (temporal_) {
    temporal_->FrameJitter(in.jitter);  // the sub-pixel offset the frame's gated draws were moved by: the overlay lands on the glass the game drew
  }
  return mirror_overlay_->Record(list, in, colour, depth);
}

bool Scene::RecordVehicleFx(const ResolveRecord& record, plume::RenderCommandList* list) {
  bool other_copy = false;
  EdramKey colour_key;
  // The pause view (photo mode, pause menu) too: the car's effects are held there (vehicle_fx_pass.h).
  EdramTargets::Target* colour = MirrorCopyColour(record, list, &other_copy, &colour_key, true);
  if (other_copy) {
    return false;  // not the game view's colour: the effects wait for the copy that is
  }
  EdramTargets::Target* depth = nullptr;
  if (colour) {
    EdramKey depth_key;
    depth_key.base_tiles = temporal::kMainDepthBase;
    depth_key.pitch = temporal::kMainPitch;
    depth_key.depth = 1;
    depth_key.format = uint8_t(xe::DepthRenderTargetFormat::kD24FS8);
    depth_key.samples = colour_key.samples;
    const EdramTargets::Target* found = edram_->Find(depth_key);
    if (found && found->texture) {
      bool unset = false;
      depth = edram_->Get(depth_key, found->height, found->scale, 0, list, &unset);
    }
  }
  VehicleFxPass::Inputs in;
  in.frame = car_frame_ ? &car_frame_->Current() : nullptr;
  in.upload = upload_;
  in.slot = slot_;
  if (temporal_) {
    temporal_->FrameJitter(in.jitter);
  }
  return vehicle_fx_->Record(list, in, colour, depth);
}

void Scene::OnClear(const ClearRecord& record, plume::RenderCommandList* list) {
  picture_copy_target_.reset();
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kClear);
  ++window_.clears;
  if (mirror_view_ && mirror_view_->suppressing()) {
    return;
  }
  if (!list || (record.flags & kEventSurfaceUnreadable)) {
    ++window_.clears_failed;
    return;
  }
  // sub_824194C0 builds the rectangle, sub_82418E48 clips it and
  // clears each requested target through its surface header.
  const RegisterWindow pre(record.state.pre, guest::kEventWindowBegin, guest::kEventWindowBytes);
  const uint32_t surfaces[guest::kSurfaceCount] = {
      pre.DeviceDword(guest::kDevColorSurfaces), pre.DeviceDword(guest::kDevColorSurfaces + 4),
      pre.DeviceDword(guest::kDevColorSurfaces + 8),
      pre.DeviceDword(guest::kDevColorSurfaces + 12), pre.DeviceDword(guest::kDevDepthSurface)};
  const auto header_dword = [&](uint32_t surface, uint32_t offset) {
    return LoadBe32(record.state.surfaces[surface] + offset);
  };
  const uint8_t device_flags = pre.DeviceByte(guest::kDevFlags);
  bool tiling_detected = false;
  int32_t header_height = 0;
  int32_t x0, y0, x1, y1;
  if (record.flags & kEventHasRect) {
    x0 = int32_t(LoadBe32(record.rect + 0));
    y0 = int32_t(LoadBe32(record.rect + 4));
    x1 = int32_t(LoadBe32(record.rect + 8));
    y1 = int32_t(LoadBe32(record.rect + 12));
  } else {
    // The whole surface: RT0's (the depth one without RT0), or the tiling
    // extent while tiling is on.
    const uint32_t sized = surfaces[0] ? 0u : 4u;
    if (!surfaces[sized]) {
      ++window_.clears_failed;
      return;
    }
    const uint32_t size_bits = header_dword(sized, 0x24);
    x0 = 0;
    y0 = 0;
    x1 = int32_t((size_bits >> 18) + 1);
    y1 = int32_t(((size_bits >> 3) & 0x7FFFu) + 1);
    header_height = y1;
    const bool tiling = EventTiling(pre, surfaces);
    if (tiling) {
      x1 = int32_t(pre.DeviceDword(guest::kDevTilingExtent));
      y1 = int32_t(pre.DeviceDword(guest::kDevTilingExtent + 4));
    }
    tiling_detected = tiling;
  }
  // The D3D viewport (floats X, Y, W, H, truncated as the guest does) and the
  // user scissor when it is on.
  const auto viewport_value = [&](uint32_t i) {
    const uint32_t bits = pre.DeviceDword(guest::kDevViewport + 4 * i);
    float f;
    std::memcpy(&f, &bits, 4);
    return int32_t(f);
  };
  const int32_t vx = viewport_value(0), vy = viewport_value(1);
  const int32_t vw = viewport_value(2), vh = viewport_value(3);
  x0 = std::max(x0, vx);
  y0 = std::max(y0, vy);
  x1 = std::min(x1, vw + vx);
  y1 = std::min(y1, vh + vy);
  if (pre.DeviceDword(guest::kDevScissorEnable) != 0) {
    x0 = std::max(x0, int32_t(pre.DeviceDword(guest::kDevScissorRect + 0)));
    y0 = std::max(y0, int32_t(pre.DeviceDword(guest::kDevScissorRect + 4)));
    x1 = std::min(x1, int32_t(pre.DeviceDword(guest::kDevScissorRect + 8)));
    y1 = std::min(y1, int32_t(pre.DeviceDword(guest::kDevScissorRect + 12)));
  }
  x0 = std::max(x0, 0);
  y0 = std::max(y0, 0);
  if (x1 <= x0 || y1 <= y0) {
    ++window_.clears_empty;
    return;
  }
  uint32_t flags = record.clear_flags;
  if (!surfaces[4]) {
    flags &= ~0x30u;  // no depth surface: no depth or stencil clear
  }
  float color[4] = {};
  if (record.flags & kEventHasColor) {
    for (uint32_t i = 0; i < 4; ++i) {
      const uint32_t bits = LoadBe32(record.color + 4 * i);
      std::memcpy(&color[i], &bits, 4);
    }
  }
  // Pitch and samples of every target cleared: the device's RB_SURFACE_INFO
  // (dev+10368), which sub_824188E0 hands to each colour clear and to the depth
  // one alike. SetRenderTarget(0) writes it from RT0's header +0x18, and
  // SetDepthStencilSurface from the depth's only while no RT0 is bound
  // (sub_824165E0). A surface's own +0x18 is the pitch it was made with, which
  // RAGE does not keep: the impostor passes pair RT0 at pitch 160 with a depth
  // surface made at 280, and a clear by the header's pitch went to a target no
  // draw reads -- the impostor depth stayed uncleared and the trees failed
  // their depth test (24.31).
  xreg::RB_SURFACE_INFO surface_info;
  surface_info.value = pre.Register(guest::reg::kRbSurfaceInfo);
  const auto note_other_pitch = [&](uint32_t surface, const EdramKey& key) {
    xreg::RB_SURFACE_INFO own;
    own.value = header_dword(surface, 0x18);
    if (own.surface_pitch == surface_info.surface_pitch &&
        own.msaa_samples == surface_info.msaa_samples) {
      return;
    }
    ++window_.clears_other_pitch;
    const uint64_t id = uint64_t(surface) | uint64_t(key.base_tiles) << 4 |
                        uint64_t(key.format) << 16 | uint64_t(own.surface_pitch) << 24 |
                        uint64_t(own.msaa_samples) << 38 | uint64_t(key.pitch) << 40 |
                        uint64_t(surface_info.msaa_samples) << 54;
    if (clear_other_pitch_logged_.size() < 16 && clear_other_pitch_logged_.insert(id).second) {
      const char* name = surface == 4 ? format::DepthTargetFormat(key.format).guest_name
                                      : format::ColorTargetFormat(key.format).guest_name;
      REXLOG_INFO(
          "[gpu] clear: {} ({}@{}) was made at pitch {} {}x and is cleared at the device's "
          "pitch {} {}x",
          surface == 4 ? "depth" : std::format("colour {}", surface), name, key.base_tiles,
          uint32_t(own.surface_pitch), MsaaSampleCount(own.msaa_samples), key.pitch,
          key.samples);
    }
  };
  // The scale a target this clear makes gets: the one a draw with these
  // surfaces would make it at -- RT0's identity's, or the depth's without RT0,
  // or before it exists the class of the image the targets hold
  // (EventImageSizeBits; with no surface bound, the clear's rectangle).
  const uint32_t sized_surface = surfaces[0] ? 0u : 4u;
  const uint32_t declared_size =
      EventImageSizeBits(pre, surfaces, record.state, SizeBitsOf(uint32_t(x1), uint32_t(y1)));
  EdramKey first_key;
  first_key.pitch = uint16_t(surface_info.surface_pitch);
  first_key.samples = uint8_t(MsaaSampleCount(surface_info.msaa_samples));
  if (sized_surface == 0) {
    xreg::RB_COLOR_INFO first_info;
    first_info.value = header_dword(0, 0x1C);
    first_key.base_tiles = uint16_t(first_info.color_base | (first_info.color_base_bit_11 << 11));
    first_key.depth = 0;
    first_key.format = uint8_t(FoldColorFormat(uint32_t(first_info.color_format)));
  } else {
    xreg::RB_DEPTH_INFO first_info;
    first_info.value = header_dword(4, 0x1C);
    first_key.base_tiles = uint16_t(first_info.depth_base | (first_info.depth_base_bit_11 << 11));
    first_key.depth = 1;
    first_key.format = uint8_t(first_info.depth_format);
    // A clear of the depth alone: the scene's or the UI's (EdramTargets::DepthLayer).
    first_key.reserved = edram_->DepthLayer(first_key, nullptr, declared_size);
  }
  const Scale clear_scale = edram_->ScaleOf(first_key, declared_size);
  if (mirror_view_ && mirror_view_->redirecting()) {
    // CHECK: that the guest's clear of the phase's rectangle (sub_82178C40 in sub_82308178) arrives here between the two markers; the view's census line counts the phases that had none.
    // THE REAR VIEW MIRROR'S PHASE (mirror_view.h): the game's clear of the phase's rectangle clears the view, never the main target; nothing that follows the main target's clears hears of it (the float
    // scene, the occlusion's depth clear value, the G-buffer's planes).
    EdramKey color_key;
    int32_t exp_bias = 0;
    if (surfaces[0]) {
      xreg::RB_COLOR_INFO color_info;
      color_info.value = header_dword(0, 0x1C);
      color_key.base_tiles = uint16_t(color_info.color_base | (color_info.color_base_bit_11 << 11));
      color_key.pitch = uint16_t(surface_info.surface_pitch);
      color_key.depth = 0;
      color_key.format = uint8_t(FoldColorFormat(uint32_t(color_info.color_format)));
      color_key.samples = uint8_t(MsaaSampleCount(surface_info.msaa_samples));
      exp_bias = int32_t(color_info.color_exp_bias);
    }
    EdramKey depth_key;
    if (surfaces[4]) {
      xreg::RB_DEPTH_INFO depth_info;
      depth_info.value = header_dword(4, 0x1C);
      depth_key.base_tiles = uint16_t(depth_info.depth_base | (depth_info.depth_base_bit_11 << 11));
      depth_key.pitch = uint16_t(surface_info.surface_pitch);
      depth_key.depth = 1;
      depth_key.format = uint8_t(depth_info.depth_format);
      depth_key.samples = uint8_t(MsaaSampleCount(surface_info.msaa_samples));
      depth_key.reserved = edram_->DepthLayer(depth_key, sized_surface == 0 ? &first_key : nullptr, declared_size);
    }
    ClearMirrorView(list, flags, color, record.z, record.stencil, x0, y0, x1, y1, color_key, exp_bias, depth_key);
    return;
  }
  // Growth copies sit outside a render pass.
  if (bound_.framebuffer) {
    list->setFramebuffer(nullptr);
    bound_.framebuffer = nullptr;
  }
  pass_timing_->Mark(list, "clear");
  marked_framebuffer_ = nullptr;
  for (uint32_t i = 0; i < kColorTargetCount; ++i) {
    if (!(flags & (1u << i)) || !surfaces[i]) {
      continue;
    }
    xreg::RB_COLOR_INFO color_info;
    color_info.value = header_dword(i, 0x1C);
    EdramKey key;
    key.base_tiles = uint16_t(color_info.color_base | (color_info.color_base_bit_11 << 11));
    key.pitch = uint16_t(surface_info.surface_pitch);
    key.depth = 0;
    key.format = uint8_t(FoldColorFormat(uint32_t(color_info.color_format)));
    key.samples = uint8_t(MsaaSampleCount(surface_info.msaa_samples));
    if (bound_.framebuffer) {
      list->setFramebuffer(nullptr);
      bound_.framebuffer = nullptr;
    }
    if (hdr_tone_ && hdr_tone_->active()) {
      // A clear of the float scene's target before the marker: the float scene no longer matches.
      hdr_tone_->OnColorClear(key);
    }
    if (layers_ && layers_->ui_phase() && layers_->OnColorClear(list, key)) {
      // The UI layer started: the UI target was put back before this clear (it drew into it).
      ResetListState();
      marked_framebuffer_ = nullptr;
    }
    bool unset = false;
    EdramTargets::Target* target =
        edram_->Get(key, uint32_t(y1), clear_scale, declared_size, list, &unset);
    if (!target) {
      ++window_.clears_failed;
      continue;
    }
    if (key == first_key) {
      edram_->NoteDeclaredScale(*target, declared_size);
    }
    const uint32_t ghost_interval = larecomp::settings::mcla_gpu_ghost_log_interval.Get();
    if (ghost_interval != 0 && frame_serial_ % ghost_interval == 0 && key.pitch == 1280 &&
        key.base_tiles == 1024) {
      REXLOG_INFO("[gpu] ghost clear frame {} {} flags {:02x}/{:04x} explicit {} "
                  "header height {} tiling {} rect ({},{})-({},{}) target {} texture {} height {}",
                  frame_serial_, DescribeEdramKey(key), device_flags, record.clear_flags,
                  (record.flags & kEventHasRect) != 0, header_height, tiling_detected, x0, y0,
                  x1, y1, static_cast<const void*>(target),
                  static_cast<const void*>(target->texture.get()), target->height);
    }
    const float* shown = color;
    const float magenta[4] = {4.0f, 0.0f, 4.0f, color[3]};
    if (temporal::MainColorSamples(key) != 0) {
      ++main_colour_clears_;
      if (cutout_magenta_) shown = magenta;
    }
    // What the hardware stores: the colour times 2^exp_bias, in the format.
    float value[4];
    EncodeColorClear(key.format, color_info.color_exp_bias, shown, value);
    plume::RenderFramebuffer* framebuffer =
        edram_->ClearColor(list, *target, plume::RenderRect(x0, y0, x1, y1), value);
    bound_.framebuffer = framebuffer;
    if (!framebuffer) {
      ++window_.clears_failed;
      continue;
    }
    ++window_.clears_color;
    note_other_pitch(i, key);
    if (gbuffer_ && gbuffer_->tracking() && temporal::MainColorSamples(key) != 0 &&
        (!scene_marker_seen_ || !gbuffer::IsPauseWorld(key.samples, view_context::Current()))) {
      // The eligible main colour's clear also clears the sidecar (gbuffer.h; also while the memory cap holds the sidecar back:
      // the clear is where the cap is looked at again).
      gbuffer_->OnColorClear(list, *target, plume::RenderRect(x0, y0, x1, y1));
      if (gbuffer_->TakeFramebufferDirty()) {
        bound_.framebuffer = nullptr;
      }
    }
  }
  if (flags & 0x30u) {
    xreg::RB_DEPTH_INFO depth_info;
    depth_info.value = header_dword(4, 0x1C);
    EdramKey key;
    key.base_tiles = uint16_t(depth_info.depth_base | (depth_info.depth_base_bit_11 << 11));
    key.pitch = uint16_t(surface_info.surface_pitch);
    key.depth = 1;
    key.format = uint8_t(depth_info.depth_format);
    key.samples = uint8_t(MsaaSampleCount(surface_info.msaa_samples));
    // With RT0 bound its colour says whose depth this is; without, the frame's phase does.
    key.reserved =
        edram_->DepthLayer(key, sized_surface == 0 ? &first_key : nullptr, declared_size);
    if (ao_ && ao_->wants_draws() && (flags & 0x10u) != 0) {
      ao_->OnDepthClear(key, record.z);
    }
    if (bound_.framebuffer) {
      list->setFramebuffer(nullptr);
      bound_.framebuffer = nullptr;
    }
    bool unset = false;
    EdramTargets::Target* target =
        edram_->Get(key, uint32_t(y1), clear_scale, declared_size, list, &unset);
    if (!target) {
      ++window_.clears_failed;
      return;
    }
    if (key == first_key) {
      edram_->NoteDeclaredScale(*target, declared_size);
    }
    const uint32_t ghost_interval = larecomp::settings::mcla_gpu_ghost_log_interval.Get();
    if (ghost_interval != 0 && frame_serial_ % ghost_interval == 0 && key.pitch == 1280 &&
        key.base_tiles == 0) {
      REXLOG_INFO("[gpu] ghost clear frame {} {} flags {:02x}/{:04x} explicit {} "
                  "header height {} tiling {} rect ({},{})-({},{}) target {} texture {} height {}",
                  frame_serial_, DescribeEdramKey(key), device_flags, record.clear_flags,
                  (record.flags & kEventHasRect) != 0, header_height, tiling_detected, x0, y0,
                  x1, y1, static_cast<const void*>(target),
                  static_cast<const void*>(target->texture.get()), target->height);
    }
    if ((flags & 0x10u) != 0 && temporal::MainDepthSamples(key) != 0) {
      cutout_depth_clear_ = {key, plume::RenderRect(x0, y0, x1, y1), record.z, true};
    }
    plume::RenderFramebuffer* framebuffer = edram_->ClearDepthStencil(
        list, *target, plume::RenderRect(x0, y0, x1, y1), (flags & 0x10u) != 0,
        (flags & 0x20u) != 0, record.z, record.stencil);
    bound_.framebuffer = framebuffer;
    if (!framebuffer) {
      ++window_.clears_failed;
      return;
    }
    ++window_.clears_depth;
    note_other_pitch(4, key);
  }
}

bool Scene::CompositeAtmosphere(plume::RenderCommandList* list, bool volume, bool shafts) {
  const HostImage* shine = shafts && shafts_ ? shafts_->PrepareComposite(list) : nullptr;
  AtmosphereShafts input{};
  const bool merge = volume && shine && shafts_ && larecomp::settings::mcla_gpu_atmosphere_merge.Get() &&
                     shafts_->MergeInput(*shine, input);
  bool merged = false;
  const bool volume_drawn = volume && vol_ && vol_->Composite(list, merge ? &input : nullptr, merged);
  const bool shafts_drawn = shine && shafts_ && shafts_->Composite(list, *shine, merged);
  return volume_drawn || shafts_drawn;
}

void Scene::OnResolve(const ResolveRecord& record, plume::RenderCommandList* list) {
  const cpu_timing::Scope cpu_scope(cpu_timing::Section::kResolveDispatch);
  ++window_.resolves;
  if (composite_census_.after()) {
    composite_census_.OnResolveAfter();
  }
  // The copy reads targets the open render pass may be writing.
  if (list && bound_.framebuffer) {
    list->setFramebuffer(nullptr);
    bound_.framebuffer = nullptr;
  }
  if (list && layers_ && layers_->ui_phase()) {
    // The first resolve of the UI target: its UI goes to the layer and the target is put back
    // for this resolve (frame_layers.h).
    layers_->OnResolve(record, list);
  }
  const bool vol_at_copy = vol_ && vol_->wants_draws() && vol_->BeforeResolve(record, list);
  const bool shafts_at_copy = shafts_ && shafts_->wants_draws() && shafts_->BeforeResolve(record, list);
  if (clouds_ && clouds_->wants_draws() && list && clouds_->BeforeResolve(record, list)) {
    ResetListState();
    marked_framebuffer_ = nullptr;
  }
  const bool atmosphere_at_copy = CompositeAtmosphere(list, vol_at_copy, shafts_at_copy);
  order_.Note(frame_order::Step::kAtmosphereComposite, atmosphere_at_copy);
  bool mirror_copy = false;
  if (mirror_view_ && mirror_view_->StampArmed() && list && RecordMirrorStamp(record, list)) {
    // The rear view mirror's picture (mirror_view.h) is stamped into the HUD's rectangle of the main colour at the first copy of it after the phase's end: after the volumetric light and the sun shafts
    // have composited (the haze does not lie over the stamp) and before the copy reads the colour. Its own layout, pipeline, viewport and framebuffer: the list state is gone.
    mirror_copy = mirror_view_->Stamped();
    ResetListState();
    marked_framebuffer_ = nullptr;
  }
  if (mirror_overlay_ && mirror_overlay_->wanted() && mirror_view_ && mirror_view_->OverlayArmed() && list && RecordMirrorGlass(record, list)) {
    // The car's side mirror glasses are drawn again into the main colour with the lookup into the view's picture (mirror_overlay.h), right after the stamp: its own layout, pipeline, viewport and framebuffer, the
    // list state is gone.
    ResetListState();
    marked_framebuffer_ = nullptr;
  }
  if (vehicle_fx_ && vehicle_fx_->Armed() && list && RecordVehicleFx(record, list)) {
    ResetListState();  // its own layout, pipeline, viewport and framebuffer (vehicle_fx_pass.h)
    marked_framebuffer_ = nullptr;
  }
  // A frame that can carry the HDR float scene keeps the range of a 7e3 colour (resolve.h).
  const bool float_scene =
      hdr_tone_ && hdr_tone_->FloatSceneLikely(temporal_ && temporal_->HoldsAaOff(false));
  ResolveCache::CaptureWrite capture;
  const bool sample = list && title_puddle_capture_ && title_puddle_capture_->sampling();
  const ResolveCache::Summary summary = resolve_->Execute(record, list, float_scene,
                                                          visual_mask_ & vis::Bit(vis::kHdr),
                                                          sample || picture_copy_target_ || mirror_copy ? &capture : nullptr);
  if (compat::ClearsPrePassDepth(cutout_clear_due_, summary.clears_main_colour)) {
    ClearPrePassDepth(list);
  }
  if (mirror_copy && capture.product) {
    mirror_view_->NoteSceneCopy(capture.product, {capture.gain, capture.swap_rb, capture.ceiling_7e3 ? 31.875f : 65504.0f});
  }
  if (picture_copy_target_ && capture.product && capture.source == *picture_copy_target_ &&
      capture.level == 0 && capture.x0 == 0 && capture.y0 == 0 &&
      capture.product->key.width == 1280 && capture.product->key.height == 720 &&
      capture.x1 == 1280 && capture.y1 == 720) {
    copied_picture_ = PictureVersionOf(capture.product);
  }
  picture_copy_target_.reset();
  if (vehicle_fx_) {
    vehicle_fx_->OnResolve(summary);  // the mid-scene depth copy arms the car effects for the copy that follows
  }
  if (sample && capture.product) {
    title_puddle_capture_->RecordResolve(*list, record, capture);
  }
  if (summary.visual_scene) {
    if (summary.visual_y0 == 0) {
      visual_hdr_key_ = summary.visual_scene->key;
      visual_hdr_rows_ = summary.visual_y1;
      visual_hdr_swap_rb_ = summary.visual_swap_rb;
    } else if (visual_hdr_rows_ == summary.visual_y0 && visual_hdr_key_ == summary.visual_scene->key &&
               visual_hdr_swap_rb_ == summary.visual_swap_rb) {
      visual_hdr_rows_ = summary.visual_y1;
    }
  }
  bool gbuffer_published = false;
  if (gbuffer_ && gbuffer_->active()) {
    // The mid-scene depth copy closes the G-buffer's window and publishes the frame (gbuffer.h), before the effects that will read it run.
    gbuffer_published = gbuffer_->OnResolve(record, summary, list, scene_marker_seen_);
    order_.Note(frame_order::Step::kGBufferPublish, gbuffer_published);
  }
  // THE FRAME'S ORDER AT THIS COPY (the game's mid-scene depth copy, 078B0000: the trigger of every pass below) IS THE TABLE IN frame_order.h: each, what it makes and
  // reads, what it must follow and why, what it Wants and the PassTiming label of its time. Every pass below that recorded notes itself right after its call (order_.Note): the notes of a frame are
  // checked against the table at the present, and frame_order_test.cpp holds this function's calls to the table's order. Move a pass here only together with its row.
  if (car_shadow_) {
    // At the same mid-scene depth copy, BEFORE the ambient occlusion's passes record (they read the map): the player car drawn again
    // from the sun, depth only (car_shadow_map.h; its own pass and target: the reset below forgets them too).
    const bool car_sun_map = car_shadow_->OnResolve(record, summary, list);
    order_.Note(frame_order::Step::kCarSunMap, car_sun_map);
  }
  const bool rt_resolve_wanted = car_rt_ && car_rt_->WantsResolve(gate_unused_rt_scene_);
  if (rt_resolve_wanted) {
    // The game's sun cascades of this frame (the shadow collector's draws, which the volumetric light reads too): the car reflections' shaded hits read the sun's visibility from them, so
    // that a car beside the player's stands in the shade of the buildings and the trees as the road does (car_rt_hit_rules.h). None where the volumetric light is off or the frame has none
    // (night, rain): the cars' own ray alone.
    car_rt_material::SunCascades cascades;
    volumetrics::VolSun sun;
    float fade = 0.0f;
    if (vol_ && vol_->wants_draws() && vol_->CurrentSun(&sun, &fade)) {
      cascades.valid = true;
      cascades.atlas_slot = sun.atlas_slot;
      cascades.count = std::min<uint32_t>(sun.cascade_count, car_rt_material::kMaxCascades);
      cascades.fade = fade;
      cascades.depth_bias = sun.depth_bias;
      for (int c = 0; c < 3; ++c) {
        cascades.right[c] = sun.right[c];
        cascades.top[c] = sun.top[c];
      }
      for (uint32_t i = 0; i < car_rt_material::kMaxCascades; ++i) {
        for (uint32_t j = 0; j < 4; ++j) {
          for (uint32_t k = 0; k < 4; ++k) {
            cascades.rows[i][j][k] = sun.cascades[i].rows[j][k];
          }
        }
        for (uint32_t k = 0; k < 4; ++k) {
          cascades.box[i][k] = sun.cascades[i].box[k];
        }
      }
    }
    car_rt_->SetSunCascades(cascades);
    car_rt_->SetTriggerView(ao_ ? ao_->TriggerView(temporal::MainDepthSamples(summary.source_key)) : nullptr);
    // The WORLD's sun, from the occlusion's pick of the main view's draws (the headlight rig's, the car shadow map's, the world frame's): the cars' own draws' light direction is not the sun
    // (-5 degrees at noon), so the hour of the reflected cars' shading came out as night by day (car_rt_material_rules.h PickFrameSun).
    double world_to_sun[3];
    car_rt_->SetWorldSun(ao_ && ao_->SunDirection(world_to_sun) ? world_to_sun : nullptr);
    if (rt_world_) {
      rt_world_->SetSunCascades(cascades);  // The world frame's hit rows use these same cascades.
    }
    // The car ray tracing structures (car_rt_scene.h): the new meshes' bottom level structures and this frame's top level, with the other cars. FIRST, before everything that traces: the
    // occlusion's ray traced term and sun ray (car_rt_ao.h) run inside the occlusion's own passes, and the self-reflection's trace (car_selfrefl.h) after them, both in this top level.
    const bool car_structures = car_rt_->OnResolve(record, summary, list, slot_);
    order_.Note(frame_order::Step::kCarStructures, car_structures);
    if (rt_world_) {
      // The builder has established the top level's view space, with or without the player's car. Write the world's light, clock and lamps into the slot's buffers. No GPU
      // command and no pass of the frame order: host visible memory the passes below read through the car scene's set (rt_world_frame.h).
      rt_world_->OnTrigger(slot_);
    }
  }
  bool shadow_recorded = false;
  if (local_shadow_) {
    // The same depth copy: the main view's opaque draws drawn again from the cars' headlights, depth only, into the atlas the lit draws of the
    // next frame read (local_shadow.h; its own pass and target: the reset below forgets them too).
    shadow_recorded = local_shadow_->OnResolve(record, summary, list, slot_);
    order_.Note(frame_order::Step::kShadowReplay, shadow_recorded);
  }
  if (light_manager_) {
    light_manager_->OnResolve(shadow_recorded);  // passive: this frame's maps, and the headlight block is checked against them
    order_.Note(frame_order::Step::kLightMaps, shadow_recorded);
  }
  const bool gi_trigger = (gi_integration_ || gi_apply_) &&
                          ScreenShared::IsTrigger(record, summary, !edram_->scene_phase(), scene_marker_seen_, false);
  if (gi_trigger && gi_integration_) {
    // The probe field must publish before AO divides bounce between the screen and the city field.
    const auto view = gbuffer_ ? gbuffer_->pause_fx_candidate() : gbuffer::PauseFxView::kNone;
    const bool has_planes = gbuffer_published && gbuffer_ && gbuffer_->frame().Has(gbuffer::kPlaneNormal) &&
                            gbuffer_->frame().Has(gbuffer::kPlaneAlbedo);
    const bool gi_field_ran = gi_integration_->OnResolve(summary, list, slot_, view, has_planes);
    order_.Note(frame_order::Step::kGiField, gi_field_ran);
  }
  if (ao_ && ao_->wants_draws()) {
    // At the game's mid-scene depth copy this records the occlusion's passes and applies it to the
    // main view's colour: they bind their own layout, pipelines and framebuffers, which the reset
    // below forgets for the next draw. The AO's frame is one call and several steps of the table (depth chain, normals, colour_pre, ray traced term, visibility, contact march, apply, and
    // at its end the screen products' publish with the Hi-Z): the order inside it is held by frame_order_test.cpp against ao.cpp.
    // CHECK: the R1 AO forwards this mode before choosing the frame plan.
    ao_->SetRtAoRawMode(ao_->rtao_wanted() && temporal_ && temporal_->RawModes().RtAo());
    float jitter[2] = {};
    if (temporal_) temporal_->FrameJitter(jitter);
    ao_->SetFrameJitter(jitter, temporal_ ? temporal_->RenderToOutput() : 1.0f);
    const bool ao_ran = ao_->OnResolve(record, summary, list, UpscalerRunning());
    order_.Note(frame_order::Step::kAo, ao_ran);
  }
  if (larecomp::settings::aa_custom_rt_lighting_fixes.Get() && temporal_ && rayregen::RowListed()) {
    temporal_->NoteTriggerSamples(temporal::MainDepthSamples(summary.source_key));
  }
  const rayregen::SignalModes regen_modes = temporal_ && rayregen::RowListed() ? temporal_->RegenModes() : rayregen::SignalModes{};
  RegenAsk regen_ask;
  if (temporal_ && (regen_modes.Ssr() || regen_modes.City() || regen_modes.Bounce())) {
    regen_ask.asked = regen_modes.Ssr();
    regen_ask.city = regen_modes.City();
    temporal_->FrameJitter(regen_ask.jitter);
  }
  const bool light_composite = vpl_ && vpl_->composite_enabled();
  if (gi_trigger && gi_apply_ && gi_apply_->wants_draws()) {
    // The probe field's apply (gi_apply.h): the bounce light the field carries, added to the main colour from the G-buffer's normal and albedo and the main depth, multiplied by the
    // occlusion's visibility, right after the occlusion's apply (which has multiplied the colour) and before the lamps' direct light (which neither of them multiplies). Binds its own layout, pipeline and
    // framebuffer: the reset below forgets them too. With no field in the frame it records nothing.
    // In a DLSS Ray Reconstruction frame, the per-pixel pass can supply its raw signal and hit distance.
    // The renderer requests raw mode only when the per-pixel pass is wanted and RawModes().RtGi() is true.
    const bool raw_gi = gi_apply_->pixel_pass_wanted() && temporal_ && temporal_->RawModes().RtGi();
    const bool capture_inputs = mc::cinematic::DenoiserInputCaptureActive() || denoiser_reference::Active();
    const bool needs_bounce_jitter = denoiser::NeedsBounceJitter(capture_inputs, gi_apply_->pixel_pass_wanted(),
        denoiser::ReadOverride().For(denoiser::Site::kBounce));
    float capture_jitter[2];
    if (needs_bounce_jitter && temporal_) temporal_->FrameJitter(capture_jitter);
    const bool gi_apply_ran = gi_apply_->OnTrigger(summary, list, gbuffer_published, slot_, raw_gi,
        regen_modes.Bounce() ? regen_ask.jitter : nullptr, light_composite,
        needs_bounce_jitter && temporal_ ? capture_jitter : nullptr);
    order_.Note(frame_order::Step::kGiApply, gi_apply_ran);
  }
  bool vpl_ran = false;
  if (vpl_ && !light_composite) {
    const float field_share = gi_apply_ ? gi_apply_->AppliedFieldShare() : 0.0f;
    vpl_ran = vpl_->OnTrigger(summary, list, gbuffer_published, slot_, field_share);
  }
  const auto finish_composite = [&] {
    if (light_composite && vpl_ && !vpl_->composite_recorded()) {
      const float field_share = gi_apply_ ? gi_apply_->AppliedFieldShare() : 0.0f;
      const bool ran = vpl_->OnTrigger(summary, list, gbuffer_published, slot_, field_share, gi_apply_);
      if (gi_apply_) gi_apply_->FinishComposite(list, ran);
    }
    const bool bounce_recorded = light_composite && vpl_ ? vpl_->hit_recorded() : vpl_ran;
    order_.Note(frame_order::Step::kVirtualBounce, bounce_recorded);
    const bool light_irradiance = vpl_ && vpl_->irradiance_recorded();
    order_.Note(frame_order::Step::kLightIrradiance, light_irradiance);
    const bool light_composited = vpl_ && vpl_->composite_recorded();
    order_.Note(frame_order::Step::kLightComposite, light_composited);
  };
  if (local_lights_ && local_lights_->wants_draws()) {
    // The deferred local lights (local_lights.h): one scissored additive draw per light into the main colour, from the G-buffer's planes and the main depth,
    // AFTER the occlusion's apply (so it does not darken the light) and before the sun shafts, the volumetric light and the game's own light volumes and glows. Binds its own layout, pipeline
    // and framebuffer: the reset below forgets them too. The headlights among the lights read the maps the replay has just recorded, through the one shadow lookup (mcla_gpu_headlight_pass).
    // When DLSS Ray Reconstruction takes the frame, the light pass can read raw one-sample-per-pixel visibility (TemporalSystem::RawModes). When Ray Reconstruction is
    // inactive, use the built-in filter.
    local_lights_->SetRtRawMode(local_lights_->rt_lights_wanted() && temporal_ && temporal_->RawModes().RtLights());
    float local_jitter[2] = {};
    if (temporal_) temporal_->FrameJitter(local_jitter);
    local_lights_->SetFrameJitter(local_jitter);
    // screen-space bounce light (ssgi_lights.h): the bounce light takes the light this pass adds in the NEXT frame's colour chain: the main colour is captured before the lights it carries and right after them (only in a
    // frame whose AO wanted the lights' pair; screen_shared.h CaptureLightsBefore / After), and the chain adds their difference, reprojected, to its radiance. Nothing here writes the main colour.
    // The light pass takes the first capture after drawing the car lights. The pair measures the world-light contribution.
    gi_bounce::Pair lights_pair;
    bool lights_before = false;
    const bool want_pair = screen_ && screen_->lights_wanted();
    if (want_pair) {
      lights_pair.frame.groups = gi_bounce::GroupsNow();
      lights_pair.capture_before = [&]() {
        lights_before = screen_->CaptureLightsBefore(record, summary, list);
        return lights_before;
      };
    }
    local_lights_->SetLightsPair(want_pair ? &lights_pair : nullptr);
    const bool local_lights_ran = local_lights_->OnResolve(record, summary, list, gbuffer_published, slot_,
                                                          light_composite ? vpl_ : nullptr, gi_apply_);
    finish_composite();
    order_.Note(frame_order::Step::kLightsBefore, lights_before);
    order_.Note(frame_order::Step::kLocalLights, local_lights_ran);
    if (lights_before && local_lights_ran) {
      const bool lights_after = screen_->CaptureLightsAfter(record, summary, list);
      order_.Note(frame_order::Step::kLightsAfter, lights_after);
    }
  } else {
    finish_composite();
  }
  bool shafts_ran = false;
  bool vol_ran = false;
  if (clouds_ && clouds_->wants_draws() && upload_) {
    // Volumetric clouds composite onto the main colour target BEFORE SunShafts::RecordSky()
    // so dense clouds naturally occlude sun shafts and cloud breaks cast crepuscular rays.
    if (clouds_->OnResolve(record, summary, list, slot_, *upload_)) {
      ResetListState();
      marked_framebuffer_ = nullptr;
    }
  }
  if (shafts_ && shafts_->wants_draws()) {
    // At the same mid-scene depth copy the sun shafts take the sky's brightness (their own passes and
    // targets: the reset below forgets them too).
    shafts_ran = shafts_->OnResolve(record, summary, list, UpscalerRunning());
    order_.Note(frame_order::Step::kShafts, shafts_ran);
  }
  if (vol_ && vol_->wants_draws()) {
    // The same depth copy again: the volumetric light's compute passes (volumetrics.h), after the car shadow map, the headlights' shadow replay, the
    // ambient occlusion and the sun shafts have recorded, so that the beams see this frame's maps.
    vol_ran = vol_->OnResolve(record, summary, list, slot_, UpscalerRunning());
    order_.Note(frame_order::Step::kVolume, vol_ran);
  }
  const bool atmosphere_at_depth = CompositeAtmosphere(list, vol_ran && vol_ && vol_->AtMidScene(),
                                                       shafts_ran && shafts_ && shafts_->AtMidScene());
  order_.Note(frame_order::Step::kAtmosphereMid, atmosphere_at_depth);
  if (rt_resolve_wanted) {
    // The check pass of the structures, over the occlusion's linear depth (it exists only after the AO's frame).
    const bool car_check = car_rt_->OnAfterOcclusion(summary, list, slot_, ao_);
    order_.Note(frame_order::Step::kCarRtCheck, car_check);
  }
  bool colour_captured = false;
  if (screen_ && screen_->capture_wanted()) {
    // The shared colour capture (screen_shared.h CapturePost): the main colour as it is after the occlusion's apply and the deferred lights, averaged over its host samples into colour_post
    // (and its history), for the consumers that want it; the car self-reflection's history pass below reads it where it can. Only while a capture is planned.
    colour_captured = screen_->CapturePost(record, summary, list);
    order_.Note(frame_order::Step::kColourPost, colour_captured);
  }
  if (colour_captured && ssr_) {
    // The screen-space reflections (ssr.h): the trace, the accumulation and the additive resolve into the main colour, right after the capture they read (a reflection is not a
    // reflection of a reflection: colour_post is made before the effect adds to the colour) and before the car self-reflection's history pass, which holds a vehicle's pixels only and so does not see
    // them (frame_order.h kSsr). The last pass of the trigger that adds to the colour; its GPU time is the labels 'ssr trace', 'ssr temporal' and 'ssr apply' (closed by 'after ssr').
    // While DLSS Ray Reconstruction takes the frame the effect runs RAW (no accumulation of its own, its hit distance written for the guide pass): TemporalSystem::RawModes, false with the plan not RR.
    const bool raw_ssr = temporal_ && temporal_->RawModes().Ssr();
    // While AMD FSR Ray Regeneration takes the frame (the DENOISER row's AMD value on a Radeon RX 9000: TemporalSystem::RegenModes, false on every other PC) the trace is the signal it denoises and the
    // resolve reads its output; a regen frame that is refused is the effect's own (ssr.h).
    const bool ssr_ran = ssr_->OnTrigger(summary, list, raw_ssr, UpscalerRunning(), regen_ask);
    order_.Note(frame_order::Step::kSsr, ssr_ran);
  }
  if (car_refl_ && car_refl_->wants_draws()) {
    // While DLSS Ray Reconstruction takes the frame the ray traced reflection of the cars runs RAW (no filter, its hit distance written): TemporalSystem::RawModes, false with the plan not RR.
    car_refl_->SetRawMode(temporal_ && temporal_->RawModes().CarRefl());
    // The same depth copy is where the next frame's car paint finds the car again: the history image (car_selfrefl.h) and the ray traced reflection of its texels (car_rt_refl.h, in this frame's
    // top level; its own pass and target: the reset below forgets them too).
    const bool car_history = car_refl_->OnResolve(record, summary, list);
    order_.Note(frame_order::Step::kCarHistory, car_history);
  }
  if (temporal_ && temporal_->WantsRrHitImages()) {
    // The reflection effects' hit distance images of this frame (null where an effect did not run raw), for the guide pass at the anchor.
    temporal_->NoteRrHit(ssr_ ? ssr_->RawHitImage() : nullptr, car_refl_ ? car_refl_->RawHitImage() : nullptr);
    // the bounce light's per-pixel pass's hit distance image (only in a frame it ran raw; mcla_gpu_dlss_rr_rt_gi 2 leaves the hit distance out).
    temporal_->NoteRrBounceHit(gi_apply_ && rr::BounceHitWanted(int(larecomp::settings::mcla_gpu_dlss_rr_rt_gi.Get())) ? gi_apply_->RawHitImage() : nullptr);
  }
  if (gbuffer_ && gbuffer_->active()) {
    // The debug view replaces what the effects above drew with a plane of the G-buffer (mcla_gpu_gbuffer_view).
    gbuffer_->DrawView(summary, list);
  }
  if (screen_ && screen_->view_active()) {
    // The shared screen products' debug view (mcla_gpu_screen_view), after the other views.
    screen_->DrawView(summary, list);
  }
  // It bound its own layout, pipeline and push constants: the next draw binds
  // everything again.
  ResetListState();
  marked_framebuffer_ = nullptr;
}

void Scene::ClearPrePassDepth(plume::RenderCommandList* list) {
  cutout_clear_due_ = false;
  if (!list || !cutout_depth_clear_.seen) return;
  const EdramTargets::Target* found = edram_->Find(cutout_depth_clear_.key);
  if (!found || !found->texture) return;
  bool unset = false;
  EdramTargets::Target* depth = edram_->Get(cutout_depth_clear_.key, found->height, found->scale, 0, list, &unset);
  if (!depth) return;
  pass_timing_->Mark(list, "clear");
  if (edram_->ClearDepthStencil(list, *depth, cutout_depth_clear_.rect, true, false, cutout_depth_clear_.z, 0)) {
    ++cutout_depth_clears_;
  }
  list->setFramebuffer(nullptr);
}

void Scene::BeforeHudMapReplay(plume::RenderCommandList* list) {
  if (list && bound_.framebuffer) list->setFramebuffer(nullptr);
  ResetListState();
  marked_framebuffer_ = nullptr;
}

void Scene::OnTilingBegin(const TilingBeginRecord&, plume::RenderCommandList*) {
  ++window_.tiling_begins;
  if (edram_->aliasing()) {
    edram_->BeginTiling();
  }
}

void Scene::OnTilingEnd(const TilingEndRecord& record, plume::RenderCommandList*) {
  ++window_.tiling_ends;
  if (!edram_->aliasing()) {
    return;
  }
  // The section's tiles, as BeginTiling left them in the device.
  const RegisterWindow pre(record.state.pre, guest::kEventWindowBegin, guest::kEventWindowBytes);
  const uint32_t count = std::min(pre.DeviceDword(guest::kDevTileCount), guest::kMaxTiles);
  EdramTile tiles[guest::kMaxTiles];
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t at = guest::kDevTileRects + 16 * i;
    tiles[i].rect = plume::RenderRect(
        int32_t(pre.DeviceDword(at)), int32_t(pre.DeviceDword(at + 4)),
        int32_t(pre.DeviceDword(at + 8)), int32_t(pre.DeviceDword(at + 12)));
    tiles[i].origin_x = int32_t(pre.DeviceDword(guest::kDevTileOrigins + 8 * i));
    tiles[i].origin_y = int32_t(pre.DeviceDword(guest::kDevTileOrigins + 8 * i + 4));
  }
  edram_->EndTiling(tiles, count);
  // The section's resolves found inherited at their tiles (reach).
  resolve_->DrainInherited();
}

void Scene::OnComposite(const CompositeRecord&, plume::RenderCommandList* list) {
  // Where the scene was composed -- the frame's last colour target -- counted
  // against what the frame draws after it.
  composite_census_.OnComposite(CompositeTarget(last_color0_));
  scene_marker_seen_ = true;
  ui_after_phone_mesh_ = false;
  ui_card_this_frame_ = false;
  ui_phase_ = true;
  ui_world_ = false;
  ui_piece_side_ = 0;
  ui_piece_vert_ = 0;
  edram_->SetScenePhase(false);
  if (ao_) {
    ao_->OnComposite();
  }
  if (shafts_) {
    shafts_->OnComposite();
  }
  if (vol_) {
    vol_->OnComposite();
  }
  if (car_refl_) {
    car_refl_->OnComposite();
  }
  if (screen_) {
    screen_->OnComposite();  // no trigger of the shared screen products after this
  }
  if (local_shadow_) {
    local_shadow_->OnComposite();
  }
  if (car_shadow_) {
    car_shadow_->OnComposite();
  }
  if (car_rt_) {
    car_rt_->OnComposite();
  }
  if (temporal_) {
    temporal_->OnComposite();
  }
  PostAa::Mode mode = post_->FrameMode();
  // FXAA and SMAA are held off while an upscaler is chosen and can run (MSAA stays the player's).
  if (temporal_ && temporal_->HoldsAaOff(mode != PostAa::Mode::kOff)) {
    mode = PostAa::Mode::kOff;
  }
  // The UI layer split (and the HDR scene) works at the composite even with no anti-aliasing.
  const bool layers = layers_ && layers_->active();
  if (!last_color0_ || !list || (mode == PostAa::Mode::kOff && !layers)) {
    return;
  }
  // The anti-aliasing reads and writes that target, and the UI layer split starts
  // at it: the scene's render pass ends first.
  if (bound_.framebuffer) {
    list->setFramebuffer(nullptr);
    bound_.framebuffer = nullptr;
  }
  bool recorded = false;
  if (mode != PostAa::Mode::kOff) {
    recorded = post_->Apply(list, slot_, mode, *last_color0_, last_color0_width_,
                            last_color0_height_);
  }
  if (layers) {
    // After the anti-aliasing: what it left in the target is the scene the layers keep. A second
    // marker in a frame with the layer started puts the target back here.
    layers_->OnComposite(list, last_color0_, last_color0_width_, last_color0_height_);
    recorded = true;
    if (hdr_tone_ && hdr_tone_->active()) {
      // HDR stage 3: the float scene is ready if it was made at this marker's target and size (the
      // render pass is closed above; the image goes to shader read).
      EdramKey key;
      uint32_t width = 0, height = 0;
      if (layers_->Region(&key, &width, &height)) {
        hdr_tone_->OnComposite(list, key, width, height);
      }
    }
  }
  if (recorded) {
    // It bound its own layout, pipelines, viewport and scissor: the next draw
    // binds everything again (the draw caches skip nothing).
    ResetListState();
    marked_framebuffer_ = nullptr;
  }
}

// ---------------------------------------------------------------------------
// statistics
// ---------------------------------------------------------------------------

void Scene::Add(Stats& into, const Stats& from) const {
  into.frames += from.frames;
  into.draws += from.draws;
  into.prepared += from.prepared;
  for (size_t i = 0; i < into.skips.size(); ++i) into.skips[i] += from.skips[i];
  for (size_t i = 0; i < into.no_effect.size(); ++i) into.no_effect[i] += from.no_effect[i];
  for (size_t i = 0; i < into.conversions.size(); ++i) into.conversions[i] += from.conversions[i];
  for (size_t i = 0; i < into.geometry_results.size(); ++i) {
    into.geometry_results[i] += from.geometry_results[i];
  }
  into.bank_checks += from.bank_checks;
  into.bank_mismatches += from.bank_mismatches;
  into.alpha_coverage_draws += from.alpha_coverage_draws;
  into.alpha_test_draws += from.alpha_test_draws;
  into.clip_disabled_draws += from.clip_disabled_draws;
  into.alpha_to_mask_draws += from.alpha_to_mask_draws;
  into.alpha_to_mask_1x += from.alpha_to_mask_1x;
  into.alpha_to_mask_biased += from.alpha_to_mask_biased;
  into.alpha_to_mask_replaced += from.alpha_to_mask_replaced;
  into.depth_bias_draws += from.depth_bias_draws;
  into.constant_uploads += from.constant_uploads;
  into.shared_uploads += from.shared_uploads;
  into.upload_bytes += from.upload_bytes;
  into.fetches += from.fetches;
  into.fetch_not_texture += from.fetch_not_texture;
  into.fetch_memo_hits += from.fetch_memo_hits;
  into.census_scale_reads += from.census_scale_reads;
  into.recorded += from.recorded;
  into.clears += from.clears;
  into.clears_color += from.clears_color;
  into.clears_depth += from.clears_depth;
  into.clears_empty += from.clears_empty;
  into.clears_failed += from.clears_failed;
  into.clears_other_pitch += from.clears_other_pitch;
  into.resolves += from.resolves;
  into.tiling_begins += from.tiling_begins;
  into.tiling_ends += from.tiling_ends;
  into.prepare_cycles += from.prepare_cycles;
  for (unsigned i = 0; i < into.shadow_draws.size(); ++i) {
    into.shadow_draws[i] += from.shadow_draws[i];
    into.shadow_prepare_cycles[i] += from.shadow_prepare_cycles[i];
  }
  into.mirror_prepared += from.mirror_prepared;
  into.env_drawn += from.env_drawn;
  into.env_held += from.env_held;
  into.env_incomplete += from.env_incomplete;
  into.mirror_recorded += from.mirror_recorded;
  into.mirror_frames += from.mirror_frames;
  into.mirror_cycles += from.mirror_cycles;
  into.mirror_class_skips += from.mirror_class_skips;
  into.pipelines_created += from.pipelines_created;
  into.pipelines_failed += from.pipelines_failed;
  into.pipeline_create_ns += from.pipeline_create_ns;
}

void Scene::CollectVisualSources(VisualSources& sources) const {
  if (tone_capture_valid_) {
    sources.images[vis::kToneCurve] = VisualSource::Image(&tone_capture_input_);
    sources.tone_output = VisualSource::Image(&tone_capture_output_);
    sources.images[vis::kToneCurve].origin = sources.tone_output.origin = tone_capture_stamp_;
    sources.images[vis::kToneCurve].draw_serial = sources.tone_output.draw_serial = tone_capture_constants_.draw_serial;
    sources.tone_constants = tone_capture_constants_;
  }
  if (local_lights_ && (visual_mask_ & vis::Bit(vis::kLocalShadowHit))) {
    sources.images[vis::kLocalShadowHit] = VisualSource::Image(local_lights_->CaptureShadowDistance());
    sources.images[vis::kLocalShadowHit].stage = vis::Stage::kRaw;
  }
  if (vol_ && (visual_mask_ & vis::Bit(vis::kVol))) {
    sources.images[vis::kVol] = VisualSource::Image(vol_->CaptureLight());
    if (!sources.images[vis::kVol].texture && vol_->CaptureEmpty()) sources.empty |= vis::Bit(vis::kVol);
  }
  if (shafts_ && (visual_mask_ & vis::Bit(vis::kShafts))) {
    sources.images[vis::kShafts] = VisualSource::Image(shafts_->CaptureLight());
    if (!sources.images[vis::kShafts].texture && shafts_->CaptureEmpty()) sources.empty |= vis::Bit(vis::kShafts);
  }
  if (resolve_ && visual_hdr_rows_ && visual_hdr_rows_ == visual_hdr_key_.height) {
    const auto* p = resolve_->Find(visual_hdr_key_, visual_hdr_key_.base_page);
    if (p && p->texture && !p->depth_source && p->format == plume::RenderFormat::R16G16B16A16_FLOAT) {
      sources.images[vis::kHdr] = {p->texture.get(), p->format, p->layout,
                                   p->scale.Edge(p->key.width), p->scale.Edge(p->key.height), 0,
                                   visual_hdr_swap_rb_};
    }
  }
  if (ao_) {
    sources.images[vis::kAo] = VisualSource::Image(ao_->CaptureAo());
    sources.images[vis::kGi] = VisualSource::Image(ao_->CaptureBounce(), 2);
    sources.images[vis::kShadowMask] = VisualSource::Image(ao_->CaptureTerm(vis::kShadowMask), vis::CaptureChannel(vis::kShadowMask, ao_->CaptureMaskChannel()));
    sources.images[vis::kShadowMask].sampling = ao_->CaptureMaskSampling();
    sources.images[vis::kShadowMask].age_known = ao_->CaptureMaskCurrent();
    sources.images[vis::kShadowCar] = VisualSource::Image(ao_->CaptureTerm(vis::kShadowCar), vis::CaptureChannel(vis::kShadowCar, 0));
    sources.images[vis::kShadowCar].sampling = vis::TermSampling(vis::kShadowCar);
    sources.images[vis::kShadowRtSun] = VisualSource::Image(ao_->CaptureTerm(vis::kShadowRtSun), vis::CaptureChannel(vis::kShadowRtSun, 0));
    sources.images[vis::kShadowRtSun].sampling = vis::TermSampling(vis::kShadowRtSun);
    sources.images[vis::kShadowContact] = VisualSource::Image(ao_->CaptureTerm(vis::kShadowContact));
    sources.images[vis::kShadowContact].stage = ao_->CaptureContactStage();
    sources.images[vis::kShadowContact].sampling = ao_->CaptureContactSampling();
    sources.images[vis::kDepth] = VisualSource::Image(ao_->CaptureTerm(vis::kDepth));
    sources.images[vis::kDepth].depth_tag_mask = ao_->CaptureDepthTagMask();
    sources.images[vis::kDepth].depth_grid = ao_->CaptureDepthGrid();
    sources.images[vis::kDepth].depth_phase = ao_->CaptureDepthPhase();
    sources.images[vis::kDepth].render_width = ao_->CaptureDepthRenderWidth();
    sources.images[vis::kDepth].render_height = ao_->CaptureDepthRenderHeight();
    for (uint32_t i = vis::kShadowMask; i <= vis::kDepth; ++i) {
      if ((visual_mask_ & (1u << i)) && !sources.images[i].texture)
        sources.absent[i] = ao_->CaptureTermAbsence(static_cast<vis::Buffer>(i));
    }
  }
  if (mirror_view_ && (visual_mask_ & vis::Bit(vis::kMirror))) {
    sources.mirror_needs_coverage = mirror_view_->CaptureNeedsCoverage();
    sources.mirror_coverage = mirror_view_->CaptureCoverage();
    sources.images[vis::kMirror] = VisualSource::Image(mirror_view_->CaptureImage());
    sources.images[vis::kMirror].age_frames = mirror_view_->CaptureAgeFrames();
    sources.images[vis::kMirror].origin = mirror_view_->CaptureOrigin();
    if (!sources.images[vis::kMirror].texture)
      sources.absent[vis::kMirror] = mirror_view_->CaptureAbsence();
  }
  if (vpl_ && vpl_->Capture()) {
    // The GI stream carries the irradiance when the virtual pass ran.
    sources.images[vis::kGi] = VisualSource::Image(vpl_->Capture());
    sources.images[vis::kGi].alternate = true;
  }
  // The probe apply writes straight into scene colour unless it makes a lookup image.
  if (!sources.images[vis::kGi].texture && gi_apply_) {
    sources.images[vis::kGi] = VisualSource::Image(gi_apply_->CaptureLookup());
    sources.images[vis::kGi].alternate = true;
  }
  if (ssr_ && ssr_->wants_draws()) {
    sources.images[vis::kRefl] = VisualSource::Image(ssr_->CaptureSignal());
  } else if (car_refl_) {
    sources.images[vis::kRefl] = VisualSource::Image(car_refl_->CaptureRtSignal());
    sources.images[vis::kRefl].alternate = true;
  }
  if (visual_mask_ & vis::Bit(vis::kReflHit)) {
    sources.images[vis::kReflHit] = VisualSource::Image(ssr_ ? ssr_->CaptureHit() : nullptr);
    // A wanted SSR path can lack a usable trace in a view or while its pipelines warm up.
    // Publish native source IDs for takes with SSR off; omit a missing SSR sample.
    sources.native_reflection_fallback = !ssr_ || !ssr_->wants_draws();
    if (sources.native_reflection_fallback && edram_ && gbuffer_) {
      sources.road_view_drawn = ScreenReflections::RoadViewDrawn(*edram_, gbuffer_->frame().frame_serial);
    }
  }
  if (ssr_ && (visual_mask_ & vis::Bit(vis::kRoadRefl))) {
    sources.images[vis::kRoadRefl] = VisualSource::Image(ssr_->CaptureRoadReflection());
  }
  if (temporal_) {
    const auto kept = temporal_->motion().kept();
    if (kept.valid && kept.frame == temporal_->frame().frame && temporal_->frame().anchor_ok) {
      sources.images[vis::kMotion] = VisualSource::Image(kept.motion);
      sources.depth = kept.depth;
    }
  }
}

void Scene::OnPresent() {
  cpu_timing::Scope cpu_scope(cpu_timing::Section::kPresentBookkeeping);
  if (title_puddle_capture_) title_puddle_capture_->EndFrame();
  pipelines_->EndFrame();  // takes the background builds that finished, then autosaves
  const uint64_t now = cycles::Now();
  if (last_present_) {
    present_intervals_.push_back(now - last_present_);
  }
  last_present_ = now;
  ++window_.frames;
  if (mirror_frame_seen_) {
    ++window_.mirror_frames;
    mirror_frame_seen_ = false;
  }
  draw_census_.OnPresent();
  target_census_.OnPresent();
  composite_census_.OnPresent();
  if (ui_sharp::CensusOn()) {
    ui_sharp_census_.OnFrame();
    if (ui_sharp_census_.Due()) {
      for (const std::string& line : ui_sharp_census_.TakeReport()) {
        REXLOG_INFO("[gpu] {}", line);
      }
    }
  }
  last_frame_had_scene_ = scene_marker_seen_;
  scene_marker_seen_ = false;
  ui_phase_ = false;
  ui_world_ = false;
  ui_piece_side_ = 0;
  ui_piece_vert_ = 0;
  if (layers_) {
    layers_->OnGuestPresent();
  }
  if (hdr_tone_) {
    hdr_tone_->OnGuestPresent();
  }
  edram_->SetScenePhase(true);  // the next frame's scene
  NoteMenuWorld();  // before the effects forget the frame
  if (headlights_) {
    // The world's sun as this frame's draws carried it (the occlusion's pick, read before its OnPresent forgets the frame): the headlights' night is the world's.
    double to_sun[3];
    headlights_->SetWorldSun(ao_ && ao_->SunDirection(to_sun) ? to_sun : nullptr);
  }
  if (ao_) {
    ao_->OnPresent();
  }
  if (shafts_) {
    shafts_->OnPresent();
  }
  if (clouds_) {
    clouds_->OnPresent();
  }
  if (vol_) {
    vol_->OnPresent();
  }
  if (car_refl_) {
    car_refl_->OnPresent();
  }
  if (ssr_) {
    ssr_->OnPresent();  // the reflections' history and idle count
  }
  if (gi_apply_) {
    gi_apply_->OnPresent(temporal_ && temporal_->RayReconstructionUsed());
  }
  if (screen_) {
    screen_->OnPresent();  // the frame boundary of the shared screen products: the frame is counted, the capture and its history trade places (after NoteMenuWorld above: it asks the camera history)
  }
  if (car_dump_) {
    car_dump_->OnPresent();  // the dump frame's census and OBJ
  }
  if (mirror_overlay_) mirror_overlay_->OnPresent();
  if (mirror_glass_) {
    mirror_glass_->OnPresent();  // the glass finder evaluates the complete frame and publishes the need (mirror_glass_need.h); BEFORE CarFrame::OnPresent, which clears the frame
  }
  if (car_frame_) {
    car_frame_->OnPresent();  // the car draw list's frame boundary
  }
  if (local_lights_) {
    local_lights_->OnPresent();  // the interval line
  }
  if (light_manager_) {
    light_manager_->OnPresent();  // passive: this frame's lights are checked and uploaded before the rig makes the next frame's set
  }
  if (headlights_) {
    headlights_->OnPresent(frame_serial_);  // the headlights seen in this frame become the lights of the next (their fades are in seconds of the scene clock at this frame)
  }
  if (car_rt_) {
    car_rt_->OnPresent();  // the frame boundary: the top level is gone, the next request counts
  }
  {
    // The frame's passes at the trigger and the end-of-scene copy, held to the table in frame_order.h: the first frame of each set of passes that ran is logged with the order they
    // ran in (the census), and so is every inversion or a pass that read what nothing before it had made (a debug build also asserts on an inversion, where it happens).
    const frame_order::Recorder::Report order = order_.End(frame_serial_);
    if (!order.census.empty()) {
      REXLOG_INFO("[gpu] frame order: {}", order.census);
    }
    if (!order.problems.empty()) {
      REXLOG_WARN("[gpu] frame order: the passes ran against the table in frame_order.h (each reported once): {}", order.problems);
    }
  }
  if (temporal_) {
    temporal_->EndFrame();
  }
  last_color0_ = nullptr;
  last_color0_width_ = 0;
  last_color0_height_ = 0;
  // The next list the renderer opens is the frame that the next guest swap closes (scene_noise.h: the tag is found by the present records executed, not by the
  // lists opened: an idle present has no list and a flush opens a second one).
  preset_anchor_ = false;
  scene_noise::OnPresent();
  ReportCutouts();
  cpu_scope.Stop();
  if (window_.frames >= kReportInterval) {
    Report("interval");
  }
}

void Scene::ReportCutouts() {
  if (!textures_ || !edram_) return;
  const bool driving = larecomp::triggers::IsDriving();
  const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  const uint32_t width = cutout_width_, height = cutout_height_;
  cutout_width_ = cutout_height_ = 0;
  if (!driving) {
    cutout_report_.Due(now, false, {});
    return;
  }
  // A frame with no cut-out drawn has nothing to report, and the line is not worth building every frame.
  if (width != 0) cutout_seen_width_ = width, cutout_seen_height_ = height;
  if (cutout_passes_.used == 0 || cutout_seen_width_ == 0 || now - cutout_looked_at_ < 0.5) return;
  cutout_looked_at_ = now;
  const bool d3d12 = ActiveBackend() == Backend::kD3D12;
  std::string switches = compat::Describe(
      compat::ParseCpuDecompress(larecomp::settings::mcla_gpu_cpu_decompress.Get()),
      larecomp::settings::mcla_gpu_alpha_floor_coarse.Get(), compat::RunningD3D12().discard_targets,
      compat::RunningD3D12(), larecomp::settings::mcla_gpu_d3d12_compare_all.Get());
  const auto add = [&switches](std::string_view text) {
    if (!switches.empty()) switches += ", ";
    switches += text;
  };
  if (cutout_test_ == compat::CutoutTest::kNever) add("mcla_gpu_cutout_test = never");
  if (cutout_test_ == compat::CutoutTest::kHalf) add("mcla_gpu_cutout_test = half");
  if (cutout_leave_out_ == compat::CutoutLeaveOut::kPrePass) add("mcla_gpu_cutout_leave_out = prepass");
  if (cutout_leave_out_ == compat::CutoutLeaveOut::kColour) add("mcla_gpu_cutout_leave_out = colour");
  if (cutout_leave_out_ == compat::CutoutLeaveOut::kShadows) add("mcla_gpu_cutout_leave_out = shadows");
  const std::string late_depth = larecomp::settings::mcla_gpu_cutout_late_depth.Get();
  if (late_depth != "auto" || cutout_late_depth_) {
    add("mcla_gpu_cutout_late_depth = " + late_depth + (cutout_late_depth_ ? " (in force)" : ""));
  }
  if (cutout_magenta_) add("mcla_gpu_cutout_magenta = true");
  const std::string setup = std::format(
      "{}, MSAA {} sample(s), upscaler {}, cut-outs drawn at {}x{}, switches: {}",
      d3d12 ? "Direct3D 12" : "Vulkan", edram_->msaa_level(),
      UpscalerRunning() ? UpscalerName(temporal_->frame().upscaler) : "off", cutout_seen_width_, cutout_seen_height_,
      switches.empty() ? "none" : switches);
  // Logged again when other passes appear: night and day have different ones.
  if (!cutout_report_.Due(now, true, setup + " | " + cutout_passes_.Classes())) return;
  const compat::CutoutCounts& n = cutout_counts_;
  const TextureCache::Made& made = textures_->made();
  REXLOG_INFO("[gpu] cut-outs: {} | this frame's cut-out draws: {} with the shader that can discard, {} without; "
              "{} write colour, {} depth only; {} alpha tested, {} by coverage alone | textures made: {} BC1, {} BC2, "
              "{} BC3, {} other blocks, {} decompressed, {} uncompressed; {} mip levels never written; on D3D12 copied "
              "from an upload buffer in copy-destination state, then moved to shader-read",
              setup, n.variant, n.no_variant, n.colour, n.depth_only, n.by_test, n.by_coverage, made.bc1,
              made.bc2, made.bc3, made.other_block, made.decompressed, made.uncompressed, made.unwritten_levels);
  REXLOG_INFO("[gpu] cut-out passes this frame, {} main colour clears, main depth cleared {} time(s) after the day pre-pass: {}",
              main_colour_clears_, cutout_depth_clears_, cutout_passes_.Describe());
}

void Scene::Finish() {
  Report("final");
  uint64_t tone_fallbacks = 0;
  for (const auto& view : tone_switch_) tone_fallbacks += view.fallbacks;
  if (tone_fallbacks != 0) {
    REXLOG_INFO("[gpu] tone curve: {} draws kept the previous curve while a switch was pending or unavailable",
                tone_fallbacks);
  }
  const Stats& t = total_;
  const double frames = t.frames ? double(t.frames) : 1.0;
  REXLOG_INFO("[gpu] scene total: {} frames, {} draws ({:.1f}/frame), {} prepared, {} skipped, "
              "{} without effect; {} pipelines ({} failed, {:.0f} ms creating); {:.2f} MiB of "
              "constants/frame; prepare {:.2f} ms/frame",
              t.frames, t.draws, double(t.draws) / frames, t.prepared,
              [&] {
                uint64_t n = 0;
                for (uint64_t v : t.skips) n += v;
                return n;
              }(),
              t.no_effect[0] + t.no_effect[1] + t.no_effect[2] + t.no_effect[3],
              pipelines_->size(),
              t.pipelines_failed,
              double(t.pipeline_create_ns) / 1e6, double(t.upload_bytes) / frames / 1048576.0,
              cycles::ToNs(t.prepare_cycles) / frames / 1e6);
}

void Scene::Report(const char* why) {
  // The TSC rate over this window, for every per-draw time below (cycles.h),
  // and the render thread's time split (thread_load.h; Report runs on it).
  cycles::Measure();
  const ThreadLoad::Sample load = CurrentThreadLoad().Take();
  const Pipelines::Stats ps = pipelines_->TakeStats();
  window_.pipelines_created += ps.created;
  window_.pipelines_failed += ps.failed;
  window_.pipeline_create_ns += ps.create_ns;
  const Stats& w = window_;
  if (w.env_drawn || w.env_held) {
    REXLOG_INFO("[gpu] env map ({}): {} drawn, {} held, {} product checks failed",
                why, w.env_drawn, w.env_held, w.env_incomplete);
  }
  if (w.frames == 0 && w.draws == 0) {
    return;
  }
  const auto views = view_context_tracker_.Take();
  REXLOG_INFO("[gpu] scene ({}): view context: {} stamped frames, {} missing; {} online stamps, {} missing after an online stamp",
              why, views.found, views.missing, views.online, views.missing_after_online);
  const double frames = w.frames ? double(w.frames) : 1.0;
  const uint64_t busy = load.total_cycles - std::min(load.total_cycles,
                                                    load.idle_cycles + load.gpu_wait_cycles);
  const double thread_cpu_ms = cycles::ToNs(busy) / frames / 1e6;
  const auto wait_ms = [&](GpuWaitKind kind) {
    return cycles::ToNs(load.GpuWaitCycles(kind)) / frames / 1e6;
  };
  // The final report runs on the thread that shuts the renderer down, whose
  // load is not the render thread's.
  const std::string thread_text =
      load.total_cycles
          ? std::format("thread cpu {:.2f} ms/frame, gpu waits {:.2f}, idle {:.2f}", thread_cpu_ms,
                        cycles::ToNs(load.gpu_wait_cycles) / frames / 1e6,
                        cycles::ToNs(load.idle_cycles) / frames / 1e6)
          : std::string("thread time not on the render thread");
  // The first interval has wait samples even though Take has no wall-clock baseline yet.
  const std::string wait_text =
      (load.total_cycles || load.gpu_wait_cycles)
          ? std::format(" | present_call_ms={:.3f} frame_fence_ms={:.3f} acquire_ms={:.3f} "
                        "present_slot_ms={:.3f}",
                        wait_ms(GpuWaitKind::kPresentCall), wait_ms(GpuWaitKind::kFrameFence),
                        wait_ms(GpuWaitKind::kAcquire), wait_ms(GpuWaitKind::kPresentSlot))
          : std::string();
  std::string skips;
  for (size_t i = 0; i < w.skips.size(); ++i) {
    if (w.skips[i]) {
      skips += std::format("{}{} {}", skips.empty() ? "" : ", ", SkipName(uint32_t(i)), w.skips[i]);
    }
  }
  std::string conversions;
  for (size_t i = 1; i < w.conversions.size(); ++i) {
    if (w.conversions[i]) {
      conversions += std::format("{}{} {}", conversions.empty() ? "" : ", ",
                                 ConversionName(uint32_t(i)), w.conversions[i]);
    }
  }
  std::string geometry;
  for (size_t i = 1; i < w.geometry_results.size(); ++i) {
    if (w.geometry_results[i]) {
      geometry += std::format("{}{} {}", geometry.empty() ? "" : ", ",
                              GeometryCache::ResultName(GeometryCache::Result(i)),
                              w.geometry_results[i]);
    }
  }
  if (census_scale_) {
    REXLOG_INFO("[gpu] census scale ({}): {} fetches of a resolve product at another scale than "
                "the draw's in {} frames",
                why, w.census_scale_reads, w.frames);
  }
  REXLOG_INFO(
      "[gpu] scene ({}): {} frames | draws {:.1f}/frame: {} prepared, {} recorded, skipped [{}], "
      "geometry [{}], no effect {} (no target {}, culled {}, no primitive {}, empty scissor {}) | "
      "clears {} ({} colour, {} depth, {} empty, {} failed, {} of a surface made at another "
      "pitch) | conversions [{}] | alpha "
      "coverage variant {} (alpha test {}, alpha to mask {}: 1x {}, biased {}, offsets replaced "
      "{}), clip disabled "
      "{}, depth bias {} | banks {} checks, {} mismatches | "
      "pipelines {} total (+{} created, {} failed, {:.1f} "
      "ms; precache {} taken, {} waited {:.1f} ms, {} made here, {} shared; background {} keys "
      "pending, {} draws skipped, {} taken ({} of keys the list lacked), wait mean {:.1f}, longest "
      "{} frames; made here {} new, {} after a failure, {} waited for a running build {:.1f} ms) "
      "| input layouts {} | samplers {} ({} fetches, {} not a texture) | constants {:.2f} "
      "MiB/frame ({} bank, {} shared uploads) | fetch memo {:.0f}% | clears {}, resolves {}, "
      "tiling {}/{} | variant pipelines failed {} (draws that fell back {}) | prepare "
      "{:.2f} ms/frame | {}{}",
      why, w.frames, double(w.draws) / frames, w.prepared, w.recorded,
      skips.empty() ? "none" : skips, geometry.empty() ? "ok" : geometry,
      w.no_effect[0] + w.no_effect[1] + w.no_effect[2] + w.no_effect[3], w.no_effect[0],
      w.no_effect[1], w.no_effect[2], w.no_effect[3], w.clears, w.clears_color, w.clears_depth,
      w.clears_empty, w.clears_failed, w.clears_other_pitch,
      conversions.empty() ? "none" : conversions, w.alpha_coverage_draws, w.alpha_test_draws,
      w.alpha_to_mask_draws, w.alpha_to_mask_1x, w.alpha_to_mask_biased,
      w.alpha_to_mask_replaced, w.clip_disabled_draws,
      w.depth_bias_draws,
      w.bank_checks, w.bank_mismatches, pipelines_->size(), ps.created, ps.failed,
      double(ps.create_ns) / 1e6, ps.precache_taken, ps.precache_waits,
      double(ps.precache_wait_ns) / 1e6, ps.precache_claimed, ps.shared, ps.pending_keys,
      ps.pending_draws, ps.pending_taken, ps.background_taken,
      ps.pending_taken ? double(ps.pending_frames_sum) / double(ps.pending_taken) : 0.0,
      ps.pending_frames_max, ps.made_here_new, ps.made_here_retry, ps.request_waits,
      double(ps.request_wait_ns) / 1e6, input_layouts_.size(), samplers_->size(), w.fetches,
      w.fetch_not_texture, double(w.upload_bytes) / frames / 1048576.0, w.constant_uploads,
      w.shared_uploads,
      (w.fetches + w.fetch_not_texture)
          ? 100.0 * double(w.fetch_memo_hits) / double(w.fetches + w.fetch_not_texture)
          : 0.0,
      w.clears, w.resolves, w.tiling_begins, w.tiling_ends, ps.variant_failed, ps.variant_fallback_draws,
      cycles::ToNs(w.prepare_cycles) / frames / 1e6, thread_text, wait_text);
  if (larecomp::settings::mcla_gpu_shadow_ledger.Get()) {
    for (unsigned i = 0; i < w.shadow_draws.size(); ++i) {
      REXLOG_INFO("[shadow ledger] render cascade {} over {} frames: {} draws, prepare and record {:.3f} ms/frame",
                  i + 1, w.frames, w.shadow_draws[i], cycles::ToNs(w.shadow_prepare_cycles[i]) / frames / 1e6);
    }
  }
  if (w.mirror_prepared != 0 || mirror_rect_.valid()) {
    // The rear view mirror's draws (mirror_draws.h), per frame of the window (every frame, not only the ones that drew it: a mirror that skips frames shows its
    // average), with the frames that drew it, what they cost to prepare and record, and whether they stay out of the main view's consumers.
    //
    REXLOG_INFO("[gpu] scene ({}): mirror: {:.1f} draws/frame ({:.1f} recorded) in {} of {} frames, prepare {:.3f} ms/frame, consumers {} ({} draws kept out of them), rectangle {},{} {}x{}", why,
                double(w.mirror_prepared) / frames, double(w.mirror_recorded) / frames, w.mirror_frames, w.frames,
                cycles::ToNs(w.mirror_cycles) / frames / 1e6, mirror_class_ ? "skipped" : "kept", w.mirror_class_skips, mirror_rect_.x, mirror_rect_.y, mirror_rect_.w,
                mirror_rect_.h);
  }
  // The waits for pipelines a capture kept from being left out (a line only once the flag was on).
  sync_builds::LogInterval(why);
  if (ab::Enabled() && std::string_view(why) == "interval") {
    // Per draw: the scene's draw count moves a few percent between windows.
    const double ms = cycles::ToNs(w.prepare_cycles) / frames / 1e6;
    const double ns_per_draw = w.draws ? cycles::ToNs(w.prepare_cycles) / double(w.draws) : 0.0;
    const size_t v = ab::B() ? 1 : 0;
    if (ab_windows_++ > 0) {
      ab_sum_[v] += ns_per_draw;
      ab_cpu_sum_[v] += thread_cpu_ms;
      ++ab_count_[v];
    }
    const auto mean = [&](const double* sums, size_t i) {
      return ab_count_[i] ? sums[i] / ab_count_[i] : 0.0;
    };
    REXLOG_INFO("[gpu] scene ({}): ab window {} prepare {:.3f} ms/frame, {:.1f} ns/draw, thread "
                "cpu {:.3f} ms/frame | means A {:.1f} ns/draw {:.3f} ms ({}), B {:.1f} ns/draw "
                "{:.3f} ms ({})",
                why, v ? "B" : "A", ms, ns_per_draw, thread_cpu_ms, mean(ab_sum_, 0),
                mean(ab_cpu_sum_, 0), ab_count_[0], mean(ab_sum_, 1), mean(ab_cpu_sum_, 1),
                ab_count_[1]);
    ab::NextWindow();
    ApplyRenderCpu();
  }
  if (present_intervals_.size() >= 2) {
    // Frame pacing: the median, the 99th percentile, the longest, and how many
    // frames took more than twice the median (V3).
    std::vector<uint64_t>& v = present_intervals_;
    std::sort(v.begin(), v.end());
    const uint64_t median = v[v.size() / 2];
    const uint64_t p99 = v[std::min(v.size() - 1, (v.size() * 99) / 100)];
    const size_t over = size_t(v.end() - std::upper_bound(v.begin(), v.end(), median * 2));
    REXLOG_INFO("[gpu] scene ({}): frame pacing: median {:.2f} ms, p99 {:.2f}, max {:.2f}, {} of "
                "{} frames over 2x the median",
                why, cycles::ToNs(median) / 1e6, cycles::ToNs(p99) / 1e6,
                cycles::ToNs(v.back()) / 1e6, over, v.size());
  }
  present_intervals_.clear();
  ReportProfile(why, frames, load);
  REXLOG_INFO("[gpu] scene ({}): {}", why, geometry_->TakeSummary(w.frames));
  REXLOG_INFO("[gpu] scene ({}): {}", why, edram_->TakeSummary());
  REXLOG_INFO("[gpu] scene ({}): {}", why, textures_->TakeSummary(w.frames));
  REXLOG_INFO("[gpu] scene ({}): {}", why, resolve_->TakeSummary(w.frames));
  REXLOG_INFO("[gpu] scene ({}): {}", why, resolve_->memory().TakeSummary(w.frames));
  if (draw_census_.active()) {
    REXLOG_INFO("[gpu] scene ({}): {}", why, draw_census_.TakeReport());
  }
  if (target_census_.active()) {
    if (const std::string text = target_census_.TakeReport(); !text.empty()) {
      REXLOG_INFO("[gpu] scene ({}): {}", why, text);
    }
  }
  REXLOG_INFO("[gpu] scene ({}): {}", why, composite_census_.TakeReport());
  Add(total_, window_);
  window_ = Stats{};
}

}  // namespace mcla::gpu
