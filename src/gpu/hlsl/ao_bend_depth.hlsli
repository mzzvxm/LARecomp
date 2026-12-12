#ifndef MCLA_AO_BEND_DEPTH_HLSLI
#define MCLA_AO_BEND_DEPTH_HLSLI

// Invert AoLinearDepth using the same projection rows, keeping the small
// reversed depth in the numerator rather than subtracting two values near 1.
float BendStoredDepth(float distance, float4 projection) {
  if (distance >= 30000.0 || distance <= 0.0) return 0.0;
  float denominator = projection.w - distance * projection.y;
  return denominator == 0.0 ? 0.0 : saturate((projection.w - projection.z +
                                             distance * (projection.x - projection.y)) / denominator);
}

#endif
