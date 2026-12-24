// MCLA GPU renderer -- the shared rear view's two passes (mirror_view.h).
//
// One source, two shaders (the CMake lines pick one with MIRROR_RESOLVE):
//   MIRROR_RESOLVE=1  the average of the host samples of the multisampled view, written whole into the single sample image the readers sample. Each sample is cleaned of NaN and infinity
//                     first (nan_guard.hlsli: one stray sample of the game's own mirror draws would spread through the average and then through the bloom of the post chain).
//   MIRROR_RESOLVE=0  the HUD stamp: the picture drawn into a rectangle of the main colour by a viewport and a scissor the size of that rectangle, a bilinear fetch of the part of the picture
//                     the crop names (the whole of it for the HUD mirror at the game's own field of view; the centred part when the view is wider than the stamp).
// The picture is in the units of the main colour: the view has its format and its exponent bias, so the stamp is a straight copy (no conversion). Over an upscaler's output, which holds the resolved
// copy of that colour, the stamp is drawn again with that copy's conversion (`convert`).
//   MIRROR_SHARP=1    nothing but zeros, drawn with only the alpha written: the game's motion blur layer under the stamp. The tone map lays that layer over the sharp scene by its alpha.

#include "host_pass_common.hlsli"
#include "nan_guard.hlsli"

#if MIRROR_SHARP
float4 main(float4 position : SV_Position) : SV_Target {
  return float4(0.0f, 0.0f, 0.0f, 0.0f);
}
#else
#if MIRROR_RESOLVE
struct MirrorViewPush {
  // x the multisampled picture's bindless slot (read as a Texture2DMS: space 1), y its sample count
  uint4 slots;
};
#else
#include "host_pass_samplers.hlsli"
struct MirrorViewPush {
  // x the picture's bindless slot (one sample)
  uint4 slots;
  // xy the stamp's top left corner in the target's pixels, zw its size in pixels
  float4 rect;
  // u0 v0 u1 v1: the part of the picture the stamp shows
  float4 crop;
  // x the factor of the resolve's copy (1 into the main colour), y not zero: red and blue change places, z the most red, green and blue hold before the factor
  float4 convert;
};
#endif

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<MirrorViewPush> g_push;
#else
ConstantBuffer<MirrorViewPush> g_push : register(b0, space4);
#endif

#if MIRROR_RESOLVE
float4 main(float4 position : SV_Position) : SV_Target {
  const int2 texel = int2(position.xy);
  const uint count = max(g_push.slots.y, 1u);
  float4 sum = float4(0.0f, 0.0f, 0.0f, 0.0f);
  [loop] for (uint s = 0u; s < count; ++s) {
    sum += NgFinite4(g_textures_ms[BindlessTextureMSIndex(g_push.slots.x)].Load(texel, s));
  }
  return sum / float(count);
}
#else
float4 main(float4 position : SV_Position) : SV_Target {
  const float2 local = (position.xy - g_push.rect.xy) / max(g_push.rect.zw, float2(1.0f, 1.0f));
  const float2 uv = lerp(g_push.crop.xy, g_push.crop.zw, saturate(local));
  float4 colour = NgFinite4(g_textures[BindlessTexture2DIndex(g_push.slots.x)].SampleLevel(g_samplers[kSamplerLinearClamp], uv, 0.0f));
  colour.rgb = min(colour.rgb, g_push.convert.z);
  colour *= g_push.convert.x;
  return g_push.convert.y != 0.0f ? colour.bgra : colour;
}
#endif
#endif  // MIRROR_SHARP
