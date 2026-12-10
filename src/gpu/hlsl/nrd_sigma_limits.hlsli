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
