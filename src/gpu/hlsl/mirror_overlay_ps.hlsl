// MCLA GPU renderer -- the side mirrors' glass overlay, the pixel stage (mirror_overlay.h).
//
// For each pixel of the redrawn glass: the eye's ray to the point is reflected about the glass's normal and the shared rear view is read where the reflected ray goes (mirror_overlay.hlsli
// MirrorOverlayUv: the planar mirror lookup, exact for what is the assumed distance beyond the glass). The colour is the picture's, in the main colour's units (the view has the main colour's format
// and exponent bias: a straight copy, as the HUD stamp); the alpha is the edge fade, so the pipeline (blend SRC_ALPHA / INV_SRC_ALPHA on the colour channels, alpha untouched) leaves the game's own
// glass where the lookup runs out of picture.

#include "host_pass_common.hlsli"
#include "host_pass_samplers.hlsli"
#include "nan_guard.hlsli"
#include "mirror_overlay.hlsli"

#ifdef __spirv__
struct DrawAddress { uint64_t address; };
[[vk::push_constant]] ConstantBuffer<DrawAddress> g_address;
#define g_draw vk::RawBufferLoad<MirrorOverlayDraw>(g_address.address, 16)
#else
ConstantBuffer<MirrorOverlayDraw> g_draw : register(b0, space4);
#endif

float4 main(MirrorOverlayVaryings input) : SV_Target {
  const MirrorOverlayDraw draw = g_draw;
  const MirrorOverlayPush p = draw.mirror;
  float3 uv = MirrorOverlayUv(p, input.view_pos);
  if (draw.mask_meta.w != 0.0) {
    const bool outside = draw.mask_meta.w == 2.0 || (draw.mask_meta.w == 3.0 && draw.mask_meta.z == 0.0);
    uv = float3(outside ? 2.0 : 0.5, 0.5, 1.0);
  }
  float coverage = 0.0;
  if (draw.mask_meta.z > 0.0) {
    coverage = g_textures[BindlessTexture2DIndex(asuint(draw.mask_meta.x))].SampleLevel(g_samplers[kSamplerLinearClamp], input.mask_uv, 0.0).r;
  }
  const float open = MirrorOverlayWeight(uv, coverage);
#if MIRROR_OVERLAY_COVERAGE
  // The replay writes no colour or depth. Its occlusion query counts only
  // samples that contributed the mirror image in the actual draw.
  clip(MirrorOverlayCoverageClip(open));
  return 0.0;
#else
  const float4 colour = g_textures[BindlessTexture2DIndex(asuint(p.delta.w))].SampleLevel(g_samplers[kSamplerLinearClamp], uv.xy, 0.0);
  float3 rgb = NgFinite3(colour.rgb);
  const float alpha = open + coverage;
  if (draw.mask_meta.z > 0.0) {
    rgb = (rgb * open + draw.mask_meta.y.xxx * coverage) / max(alpha, 1e-6);
  }
  return float4(rgb, alpha);
#endif
}
