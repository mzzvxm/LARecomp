// MCLA GPU renderer -- car light effects, the pixel stage (vehicle_fx_pass.h): the picture times the vertex colour,
// added to the HDR scene (blend ONE / ONE on the colour channels; the alpha is not written). The picture's alpha
// masks it.

#include "host_pass_common.hlsli"
#include "host_pass_samplers.hlsli"
#include "nan_guard.hlsli"
#include "vehicle_fx.hlsli"

struct VehicleFxPush {
  uint picture;  // bindless slot
  uint sampler;  // descriptors.h: linear clamp or linear wrap
  uint2 unused;
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<VehicleFxPush> g_push;
#else
ConstantBuffer<VehicleFxPush> g_push : register(b0, space4);
#endif

float4 main(VehicleFxVaryings input) : SV_Target {
  const float4 texel = g_textures[BindlessTexture2DIndex(g_push.picture)].Sample(g_samplers[BindlessSamplerIndex(g_push.sampler)], input.uv);
  return float4(NgFinite3(texel.rgb * texel.a * input.colour), 0.0);
}
