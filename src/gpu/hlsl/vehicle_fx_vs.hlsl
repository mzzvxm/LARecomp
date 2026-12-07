// MCLA GPU renderer -- car light effects, the vertex stage (vehicle_fx_pass.h). The vertices arrive in the host's clip
// space (vehicle_fx.h Build projects them), so they only pass through. On Vulkan dxc flips the output y (-fvk-invert-y).

#include "vehicle_fx.hlsli"

struct VsInput {
  [[vk::location(0)]] float4 position : POSITION;
  [[vk::location(1)]] float2 uv : TEXCOORD0;
  [[vk::location(2)]] float3 colour : COLOR0;
};

VehicleFxVaryings main(VsInput input) {
  VehicleFxVaryings o;
  o.position = input.position;
  o.uv = input.uv;
  o.colour = input.colour;
  return o;
}
