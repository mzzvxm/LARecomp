struct Constants { float4 value; };
[[vk::push_constant]] ConstantBuffer<Constants> constants;
[[vk::binding(3, 0)]] Texture2D<float4> image;
[[vk::binding(0, 1)]] SamplerState image_sampler;
[[vk::binding(0, 2)]] Texture2D<float4> image2;
[[vk::binding(0, 3)]] Texture2D<float4> image3;
[[vk::binding(0, 4)]] Texture2D<float4> image4;
[[vk::binding(0, 5)]] Texture2D<float4> image5;
[[vk::binding(0, 6)]] Texture2D<float4> image6;
[[vk::binding(0, 7)]] Texture2D<float4> image7;

float4 main(float4 position : SV_Position) : SV_Target {
  return image.SampleLevel(image_sampler, position.xy, 0) + constants.value +
      image2.Load(int3(0, 0, 0)) + image3.Load(int3(0, 0, 0)) +
      image4.Load(int3(0, 0, 0)) + image5.Load(int3(0, 0, 0)) +
      image6.Load(int3(0, 0, 0)) + image7.Load(int3(0, 0, 0));
}
