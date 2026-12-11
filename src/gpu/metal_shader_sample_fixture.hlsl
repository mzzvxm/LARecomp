struct Constants { float4 add; };
[[vk::push_constant]] ConstantBuffer<Constants> constants;
[[vk::binding(0, 0)]] Texture2D<float4> image;
float4 main(float4 position : SV_Position) : SV_Target {
  return image.Load(int3(uint2(position.xy), 0)) + constants.add;
}
