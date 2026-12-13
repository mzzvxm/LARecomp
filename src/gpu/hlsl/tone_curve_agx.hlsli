// Based on Benjamin Wrensch's Minimal AgX (MIT), see LICENSES/minimal_agx_mit.txt.
// https://iolite-engine.com/blog_posts/minimal_agx_implementation
// The upstream values derive from Troy Sobotka's AgX configuration.
// Original source block SHA-256: a93ad2236ee8b624f9f1e160b419dada74c94ba13b50348cd242bba607b0d178.
// The HDR extension scales the display-linear SDR transform to the display
// peak; its exposure is calibrated by the caller to match mid-grey.
#ifndef MCLA_TONE_CURVE_AGX_HLSLI
#define MCLA_TONE_CURVE_AGX_HLSLI
static const float3x3 kAgxInset = {
    {0.842479062253094f, 0.0784335999999992f, 0.0792237451477643f},
    {0.0423282422610123f, 0.878468636469772f, 0.0791661274605434f},
    {0.0423756549057051f, 0.0784336f, 0.879142973793104f},
};
static const float3x3 kAgxOutset = {
    {1.19687900512017f, -0.0980208811401368f, -0.0990297440797205f},
    {-0.0528968517574562f, 1.15190312990417f, -0.0989611768448433f},
    {-0.0529716355144438f, -0.0980434501171241f, 1.15107367264116f},
};
float3 AgxContrast(float3 x) {
  float3 x2 = x*x, x4 = x2*x2;
  return 15.5f*x4*x2 - 40.14f*x4*x + 31.96f*x4 - 6.868f*x2*x + 0.4298f*x2 + 0.1191f*x - 0.00232f;
}
float3 ToneAgx(float3 color, float exposure, float peak) {
  if (all(color <= 0.0f)) return 0.0f;
  color = max(mul(kAgxInset, max(color, 0.0f) * exposure), 1e-10f);
  color = (clamp(log2(color), -12.47393f, 4.026069f) + 12.47393f) / 16.499999f;
  color = mul(kAgxOutset, AgxContrast(color));
  color = pow(max(color, 0.0f), 2.2f);
  // The published inverse matrix is rounded, so normalize each channel at
  // the fitted endpoint to make neutral highlights reach the same peak.
  const float3 white = pow(mul(kAgxOutset, float3(0.99858f, 0.99858f, 0.99858f)), 2.2f);
  return saturate(color / white) * max(peak, 0.0f);
}
#endif
