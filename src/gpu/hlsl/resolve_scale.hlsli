// The guest texels [x, y] whose encode sample is raw, inside [rect0, rect1).
// For u = guest texel + offset the sample is max(floor((2*u + 1)*n/40), fill).
int2 OwnedTexels(int raw, int fill, int n, int offset, int rect0, int rect1) {
  if (raw < fill) {
    return int2(1, 0);
  }
  // The fill sample also owns every texel below it.
  const int first = raw == fill ? 0 : (40 * raw + n - 1) / (2 * n);
  const int last_numerator = 40 * raw + 39 - n;
  const int last = last_numerator < 0 ? -1 : last_numerator / (2 * n);
  return int2(max(first - offset, rect0), min(last - offset, rect1 - 1));
}

// The centre sample and rounded edge of guest texels at a scale in twentieths.
uint2 ResolveEncodeSample(uint2 texel, uint n) {
  return (texel * 2u + 1u) * n / 40u;
}

uint2 ResolveEncodeEdge(uint2 texel, uint n) {
  return (texel * n + 10u) / 20u;
}
