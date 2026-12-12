// WARP test helper: read the same uint visibility as the contact pixel pass.
#include "ao_contact_bend.hlsli"
Texture2D<uint> g_atomic_shadow : register(t0, space0);
#ifdef __spirv__
[[vk::image_format("r32f")]]
#endif
RWTexture2D<float> g_shadow : register(u2, space0);

struct BendPush {
  float4 light;
  int2 wave_offset;
  float2 inverse_size;
  float thickness;
  float bilinear_threshold;
  float contrast;
  uint debug_view;
};
#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<BendPush> g_push;
#else
ConstantBuffer<BendPush> g_push : register(b0, space1);
#endif

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint2 size = uint2(round(1.0 / g_push.inverse_size));
  if (any(id.xy >= size)) return;
  g_shadow[id.xy] = ContactBendVisibility(g_atomic_shadow.Load(int3(id.xy, 0)));
}
