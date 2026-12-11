[[vk::binding(0, 3)]] SamplerState image_sampler;
[[vk::binding(2, 3)]] Texture2D<float4> image;
float4 main(float4 position : SV_Position) : SV_Target {
  return image.SampleLevel(image_sampler, float2(1.25, 0.5), 0);
}
