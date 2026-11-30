struct BodyVertex {
  float4 position : SV_Position;
  nointerpolation float3 center : TEXCOORD0;
  nointerpolation float4 right : TEXCOORD1;
  nointerpolation float4 up : TEXCOORD2;
  nointerpolation float4 back : TEXCOORD3;
};
