struct Constants { uint texture_index; uint sampler_index; };
[[vk::push_constant]] ConstantBuffer<Constants> constants;
Texture2D<float4> images[] : register(t0, space0);
SamplerState samplers[] : register(s0, space1);
float4 main(float4 position : SV_Position) : SV_Target {
  return images[constants.texture_index].SampleLevel(samplers[constants.sampler_index], float2(1.25, 0.5), 0);
}
