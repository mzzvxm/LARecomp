#include "ao_bend_depth.hlsli"

Texture2D<float> g_linear : register(t0, space0);
#ifdef __spirv__
[[vk::image_format("r32f")]]
#endif
RWTexture2D<float> g_depth : register(u1, space0);
#ifdef __spirv__
[[vk::image_format("r32ui")]]
#endif
RWTexture2D<uint> g_shadow : register(u2, space0);

struct PreparePush {
  float4 projection;
  uint2 size;
};
#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<PreparePush> g_push;
#else
ConstantBuffer<PreparePush> g_push : register(b0, space1);
#endif

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= g_push.size)) return;
  g_depth[id.xy] = BendStoredDepth(g_linear.Load(int3(id.xy, 0)), g_push.projection);
  // Bend's sky early-out leaves its output untouched.
  g_shadow[id.xy] = asuint(1.0);
}
