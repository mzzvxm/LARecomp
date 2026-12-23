// MCLA GPU renderer -- volumetric clouds, pass 0: which march texels have anything to show (cs_6_0).
// Writes 1 to g_out1.x where some pixel or sample under the texel is sky or scenery a cloud could be in front of.

#include "bindless_slots.hlsli"

#ifndef CLOUDS_MS
#define CLOUDS_MS 0
#endif

// The bindless heap's textures; the main depth is one of them (bindless_slots.hlsli).
#if CLOUDS_MS
Texture2DMS<float4> g_textures_ms[] : register(t0, space0);
#define CLOUD_DEPTH(p, s) g_textures_ms[BindlessTextureMSIndex(g_push.dim_slots.z)].Load(p, s).r
#else
Texture2D<float4> g_textures[] : register(t0, space0);
#define CLOUD_DEPTH(p, s) g_textures[BindlessTexture2DIndex(g_push.dim_slots.z)].Load(int3(p, 0)).r
#endif
ByteAddressBuffer g_clouds : register(t0, space3);
#ifdef __spirv__
[[vk::image_format("rg32f")]] RWTexture2D<float2> g_out1 : register(u1, space4);
#else
RWTexture2D<float2> g_out1 : register(u1, space4);
#endif

struct CoverPush {
  uint4 dim_slots;  // x, y: march size, z: main depth slot
  uint4 extra;      // x, y: render size, z: depth samples
};

#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<CoverPush> g_push;
#else
ConstantBuffer<CoverPush> g_push : register(b0, space5);
#endif

#include "clouds_cover.hlsli"

// Byte offsets into CloudGpuConstants (clouds_types.h).
static const uint kO_cover_lin = 960u;   // float4: P22, P23, P32, P33
static const uint kO_cover_view = 976u;  // float4: tan_half_fov_x, tan_half_fov_y, nearest cloud distance, unused

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID) {
  const uint2 dim = g_push.dim_slots.xy;
  if (tid.x >= dim.x || tid.y >= dim.y) {
    return;
  }
#if CLOUDS_MS
  const uint samples = g_push.extra.z;
#else
  const uint samples = 1u;
#endif
  const bool open = CloudTexelShows(tid.xy, dim, g_push.extra.xy, samples, asfloat(g_clouds.Load4(kO_cover_lin)),
                                    asfloat(g_clouds.Load4(kO_cover_view)));
  g_out1[tid.xy] = float2(open ? 1.0f : 0.0f, 0.0f);
}
