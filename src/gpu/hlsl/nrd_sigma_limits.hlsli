// The packed disc radius and the native-pixel limit of the SIGMA spatial kernel.
static const float kSigmaDiscFit = 1.5;
static const float kSigmaKernelPixels = 32.0;
// A sampled disc already carries the penumbra in its hit distribution.
static const float kSigmaSampledDiscWeight = 32.0 / 255.0;

// Count footprints beyond one grid's nominal 32-pixel radius, before the
// sampled-disc weight. This conservative measure does not hand off the frame.
bool SunGridOverBound(float radius) { return radius > kSigmaKernelPixels; }

// The projected radius is in pixels of the SIGMA input grid, not the output.
float SigmaProjectedRadius(float distance, float tangent, float viewZ, float tanY, float gridHeight)
{
    return kSigmaDiscFit * distance * tangent * gridHeight / (2.0 * tanY * viewZ);
}

bool SigmaNearBlocker(float distance, float radius)
{
    return distance > 0.0 && distance < 65504.0 && radius <= kSigmaKernelPixels;
}

// The fixed spatial taps dominate very small discs. Reduce the packed
// radius there, and retain the calibrated wide-disc response above 12 px.
float SigmaRadiusWeight(float packedRadiusPixels, float renderToOutput)
{
    const float scale = saturate(renderToOutput);
    // Evaluate the native-calibrated correction on the corresponding output
    // grid; the fixed-tap floor still follows the actual render grid.
    const float nativeRadius = packedRadiusPixels / max(scale, 1e-6);
    const float bias = 2.9 * saturate((12.0 - nativeRadius) / 8.0);
    // The fixed-tap minimum was calibrated at native resolution. Scale it to
    // render pixels before the upscaler expands the result to output pixels.
    return max(1.0 - bias / max(nativeRadius, 1e-6), 0.5 * scale);
}
