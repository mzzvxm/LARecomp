#include "NRD.hlsli"

Texture2D<float> g_distance : register(t0);
#ifdef __spirv__
[[vk::image_format("r16f")]]
#endif
RWTexture2D<float> g_normalized : register(u1);

struct Push { float reach; };
#ifdef __spirv__
[[vk::push_constant]] ConstantBuffer<Push> g_push;
#else
ConstantBuffer<Push> g_push : register(b0, space1);
#endif

[numthreads(8, 8, 1)]
void Pack(uint3 id : SV_DispatchThreadID) {
  uint width, height;
  g_distance.GetDimensions(width, height);
  if (id.x >= width || id.y >= height) return;
  const float hit = g_distance.Load(int3(id.xy, 0));
  // Keep bounded misses open; compress hit distances while retaining their relative distance for REBLUR.
  g_normalized[id.xy] = hit < 0.0f ? 1.0f : saturate(hit / g_push.reach) * (1.0f / 1024.0f);
}
