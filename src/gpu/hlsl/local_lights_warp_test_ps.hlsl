// Software-adapter test of the local-light shader's dry pool and finite-source energy.
#include "gbuffer_common.hlsli"
#include "local_light.hlsli"

cbuffer TestPush : register(b0, space4) { uint4 test_push0; uint4 test_push1; };
float LpStoredDepth(int px, int py) { return 1.0; }

float4 main(float4 p : SV_Position) : SV_Target {
  LlLight light = (LlLight)0;
  light.pos = float3(0.0, 0.7, 0.0);
  light.dir = float3(-1.0, 0.0, 0.0);
  light.range = 50.0;
  light.cos_outer = 0.7; light.cos_inner = 0.9;
  light.law = LL_LAW_HEADLIGHT; light.source = LL_SOURCE_HEADLIGHT;
  light.color = float3(1, 1, 1); light.law_a = 26.0;
  LpGlobals g = (LpGlobals)0;
  g.position = float3(-15, 2, 0); g.gain = 1.0; g.exposure = 1.0; g.night = 1.0;
  float3 normal = float3(0, 1, 0), albedo = float3(1, 1, 1);
  LpMaterial mat = LpMakeMaterial(0.3, GB_CLASS_ROAD, false, true, false);

  if (test_push1.z == 1) {
    uint i = (uint)p.x / 64, j = (uint)p.x % 64;
    float3 world = float3(-2.0 - 28.0 * (i + 0.5) / 64.0, 0, -8.0 + 16.0 * (j + 0.5) / 64.0);
    return float4(LpPixelLight(light, g, world, normal, albedo, 1).x,
                  LpPixelLightPbr(light, g, world, normal, albedo, 1, mat).x, 0, 1);
  }

  // Each pixel integrates one azimuth; the host sums them over the hemisphere.
  const float views[7] = {0.01, 0.04, 0.1, 0.15, 0.4, 0.8, 1.0};
  const float roughnesses[5] = {0.05, 0.1, 0.3, 0.7, 1.0};
  uint index = test_push1.z >= 2 ? test_push1.z - 2 : 0;
  float nv = test_push1.z >= 2 ? views[index / 5] : 0.15;
  float roughness = test_push1.z >= 2 ? roughnesses[index % 5] : 0.1;
  float3 n = float3(0, 0, 1), v = float3(sqrt(1 - nv * nv), 0, nv);
  PbrSurface surface = PbrMakeSurface(n, float3(1, 1, 1), roughness, 0.0, 0.04);
  float phi = 2 * kPbrPi * p.x / 1024.0;
  float specular = 0.0, diffuse = 0.0;
  for (int i = 0; i < 512; ++i) {
    float mu = (i + 0.5) / 512.0, radius = sqrt(1 - mu * mu);
    float3 direction = float3(radius * cos(phi), radius * sin(phi), mu);
    PbrSphereLobes lobes = LpSphereLobes(surface, v, direction * 5.0, 0.08);
    specular += lobes.specular.x; diffuse += lobes.diffuse.x * mu;
  }
  return float4(0, 0, specular / 512.0, diffuse / 512.0);
}
