// The packed disc radius and the native-pixel limit of the SIGMA spatial kernel.
static const float kSigmaDiscFit = 1.5;
static const float kSigmaKernelPixels = 32.0;

// The fixed spatial taps dominate very small discs. Reduce the packed
// radius there, and retain the calibrated wide-disc response above 12 px.
float SigmaRadiusWeight(float packedRadiusPixels)
{
    const float bias = 2.9 * saturate((12.0 - packedRadiusPixels) / 8.0);
    return max(1.0 - bias / max(packedRadiusPixels, 1e-6), 1.0 / 255.0);
}
