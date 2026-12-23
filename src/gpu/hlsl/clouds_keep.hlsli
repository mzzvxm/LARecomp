// Whether the march texel `p` is marched: some texel within kCloudKeepTexels of it shows (clouds_cover.hlsli).
// The includer defines CLOUD_MASK(q) as the mask's value at texel q.
#ifndef MCLA_GPU_CLOUDS_KEEP_HLSLI
#define MCLA_GPU_CLOUDS_KEEP_HLSLI

bool CloudTexelKept(int2 p, int2 dim) {
  const int2 lo = max(p - kCloudKeepTexels, int2(0, 0));
  const int2 hi = min(p + kCloudKeepTexels, dim - 1);
  [loop] for (int y = lo.y; y <= hi.y; ++y) {
    [loop] for (int x = lo.x; x <= hi.x; ++x) {
      if (CLOUD_MASK(int2(x, y)) > 0.5f) return true;
    }
  }
  return false;
}

#endif  // MCLA_GPU_CLOUDS_KEEP_HLSLI
