struct Constants { float4 value; };
[[vk::push_constant]] ConstantBuffer<Constants> constants;
[[vk::binding(3, 0)]] Texture2D<float4> image;
[[vk::binding(0, 1)]] SamplerState image_sampler;

float4 main(float4 position : SV_Position) : SV_Target {
  return image.SampleLevel(image_sampler, position.xy, 0) + constants.value;
}
