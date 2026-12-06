// MCLA GPU renderer -- light effects fixed to a car (vehicle_fx_pass.h), shared by both stages.

#ifndef MCLA_GPU_VEHICLE_FX_HLSLI
#define MCLA_GPU_VEHICLE_FX_HLSLI

struct VehicleFxVaryings {
  float4 position : SV_Position;
  float2 uv : TEXCOORD0;
  float3 colour : TEXCOORD1;
};

#endif  // MCLA_GPU_VEHICLE_FX_HLSLI
