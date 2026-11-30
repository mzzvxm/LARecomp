#include "car_body_shadow_vertex.hlsli"

BodyVertex main(uint vertex : SV_VertexID, float4 rect : TEXCOORD0, float4 center : TEXCOORD1,
                float4 right : TEXCOORD2, float4 up : TEXCOORD3, float4 back : TEXCOORD4) {
  const uint corners[6] = {0, 1, 2, 2, 1, 3};
  const uint corner = corners[vertex];
  BodyVertex out_vertex;
  out_vertex.position = float4(lerp(rect.xy, rect.zw, float2(corner & 1u, corner >> 1u)), 0.0f, 1.0f);
  out_vertex.center = center.xyz;
  out_vertex.right = right;
  out_vertex.up = up;
  out_vertex.back = back;
  return out_vertex;
}
