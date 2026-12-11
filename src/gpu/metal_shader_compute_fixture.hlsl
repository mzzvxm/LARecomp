struct Constants { uint base; };
[[vk::push_constant]] ConstantBuffer<Constants> constants;
[[vk::binding(0, 0)]] RWByteAddressBuffer output_buffer;
[numthreads(8, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  output_buffer.Store(id.x * 4, constants.base + id.x * 3);
}
