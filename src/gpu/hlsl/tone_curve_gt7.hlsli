// GT7 tone mapping based on Polyphony Digital's SIGGRAPH 2025 reference,
// version 1.0, SHA-256 94df7e7e310b9423ebb5aaaa29416f376ebbae66e0948fb259f8688314b29822.
// Copyright (c) 2025 Polyphony Digital Inc. MIT; see LICENSES/gt7_mit.txt.
//
// The reference's SDR curve was calibrated for 250-nit paper white. Scale its
// toe midpoint with paper white so the same relative placement works at the
// caller's paper white (100 nits for SDR). PQ and ICtCp still use absolute
// luminance. Exposure is supplied separately to match the chosen mid-grey.

#ifndef MCLA_TONE_CURVE_GT7_HLSLI
#define MCLA_TONE_CURVE_GT7_HLSLI

static const float3x3 kGt709To2020 = {
    {0.627404f, 0.329283f, 0.043313f},
    {0.069097f, 0.919540f, 0.011362f},
    {0.016391f, 0.088013f, 0.895595f},
};
static const float3x3 kGt2020To709 = {
    { 1.660491f, -0.587641f, -0.072850f},
    {-0.124550f,  1.132900f, -0.008350f},
    {-0.018151f, -0.100579f,  1.118730f},
};

float Gt7Curve(float x, float peak, float midpoint) {
  x = max(x, 0.0f);
  float k = (0.444f - 1.0f) / (0.25f - 1.0f);
  float shoulder = peak * (0.444f + k) - peak * k * exp((0.444f - x / peak) / k);
  float w = smoothstep(0.0f, midpoint, x);
  float toe = midpoint * pow(x / midpoint, 1.280f);
  return x < 0.444f * peak ? lerp(toe, x, w) : shoulder;
}

float3 Gt7Pq(float3 linear100) {
  float3 p = pow(max(linear100, 0.0f) / 100.0f, 2610.0f / 16384.0f);
  return pow((3424.0f / 4096.0f + (2413.0f / 128.0f) * p) /
             (1.0f + (2392.0f / 128.0f) * p), 2523.0f / 32.0f);
}

float3 Gt7PqInverse(float3 value) {
  float3 p = pow(saturate(value), 32.0f / 2523.0f);
  float3 decoded = max(p - 3424.0f / 4096.0f, 0.0f) /
                  ((2413.0f / 128.0f) - (2392.0f / 128.0f) * p);
  return 100.0f * pow(decoded, 16384.0f / 2610.0f);
}

float3 Gt7ToIctcp(float3 rgb) {
  float3 lms = float3(dot(rgb, float3(1688, 2146, 262)),
                      dot(rgb, float3(683, 2951, 462)),
                      dot(rgb, float3(99, 309, 3688))) / 4096.0f;
  float3 p = Gt7Pq(lms);
  return float3(dot(p, float3(2048, 2048, 0)), dot(p, float3(6610, -13613, 7003)),
                dot(p, float3(17933, -17390, -543))) / 4096.0f;
}

float3 Gt7FromIctcp(float3 ictcp) {
  float3 p = float3(ictcp.x + 0.00860904f * ictcp.y + 0.11103f * ictcp.z,
                    ictcp.x - 0.00860904f * ictcp.y - 0.11103f * ictcp.z,
                    ictcp.x + 0.560031f * ictcp.y - 0.320627f * ictcp.z);
  float3 lms = Gt7PqInverse(p);
  return max(float3(dot(lms, float3(3.43661f, -2.50645f, 0.0698454f)),
                    dot(lms, float3(-0.79133f, 1.9836f, -0.192271f)),
                    dot(lms, float3(-0.0259499f, -0.0989137f, 1.12486f))), 0.0f);
}

// peak and input/output are in caller linear units; paper_white is in nits.
float3 ToneGt7(float3 color, float exposure, float peak, float paper_white) {
  if (all(color <= 0.0f)) return 0.0f;
  float unit = max(paper_white, 1e-4f) / 100.0f;
  float p = max(peak * unit, 1e-6f);
  float midpoint = max(0.538f * paper_white / 250.0f, 1e-6f);
  float3 rgb = max(mul(kGt709To2020, max(color, 0.0f)) * (exposure * unit), 0.0f);
  float3 ucs = Gt7ToIctcp(rgb);
  float3 skewed = float3(Gt7Curve(rgb.x, p, midpoint), Gt7Curve(rgb.y, p, midpoint),
                         Gt7Curve(rgb.z, p, midpoint));
  float3 skewed_ucs = Gt7ToIctcp(skewed);
  float peak_i = Gt7ToIctcp(p.xxx).x;
  float chroma = 1.0f - smoothstep(0.98f, 1.16f, ucs.x / max(peak_i, 1e-6f));
  float3 scaled = Gt7FromIctcp(float3(skewed_ucs.x, ucs.yz * chroma));
  float3 mapped = min(lerp(skewed, scaled, 0.6f), p) / unit;
  return clamp(mul(kGt2020To709, mapped), 0.0f, peak);
}

#endif
