// ACES fitted display transform by Stephen Hill, from Baking Lab by MJP and
// David Neubelt, MIT. Source: TheRealMJP/BakingLab, commit
// c3868af50d72afc13cdfe513a1e0c6a4fafdac8c, BakingLab/ACES.hlsl.
// Copyright (c) 2016 MJP. See LICENSES/bakinglab_mit.txt.
//
// This fit targets SDR. For HDR we use its normalized shape up to the display
// peak and adjust the input exposure so scene-linear 0.18 lands at a supplied
// mid-grey value. This peak scaling is an LARecomp extension, not an ACES HDR
// output transform. Inputs and outputs are linear Rec.709 in game units.

#ifndef MCLA_TONE_CURVE_ACES_HLSLI
#define MCLA_TONE_CURVE_ACES_HLSLI

static const float3x3 kToneAcesInput = {
    {0.59719, 0.35458, 0.04823},
    {0.07600, 0.90834, 0.01566},
    {0.02840, 0.13383, 0.83777},
};
static const float3x3 kToneAcesOutput = {
    { 1.60475, -0.53108, -0.07367},
    {-0.10208,  1.10813, -0.00605},
    {-0.00327, -0.07276,  1.07602},
};

// Solve the neutral fit's quadratic for the input producing target/peak.
float ToneAcesExposure(float grey, float peak) {
  float y = clamp(grey / max(peak, 1e-6f), 0.0f, 0.999999f);
  float a = 1.0f - 0.983729f * y;
  float b = 0.0245786f - 0.4329510f * y;
  float c = -0.000090537f - 0.238081f * y;
  float x = (-b + sqrt(max(b * b - 4.0f * a * c, 0.0f))) / (2.0f * a);
  return x / 0.18f;
}

float3 ToneAces(float3 color, float grey, float peak) {
  color = max(color, 0.0f) * ToneAcesExposure(grey, peak);
  color = mul(kToneAcesInput, color);
  float3 a = color * (color + 0.0245786f) - 0.000090537f;
  float3 b = color * (0.983729f * color + 0.4329510f) + 0.238081f;
  color = mul(kToneAcesOutput, a / b);
  return saturate(color) * max(peak, 0.0f);
}

#endif
