// Which pixels of the cloud march can be seen at all. The composite shows no cloud on scenery nearer than the lowest
// cloud layer can be, so a march texel whose surroundings hold only such scenery is not marched.
#ifndef MCLA_GPU_CLOUDS_COVER_HLSLI
#define MCLA_GPU_CLOUDS_COVER_HLSLI

// Texels kept around a texel that shows: 1 for the composite's 2x2 upsample, 1 for the temporal resolve's 3x3 clamp
// and 1 for the camera moving under the history.
static const int kCloudKeepTexels = 3;

// `stored` is the main depth (reverse Z, 0 = sky), `lin` the projection's depth rows (P22, P23, P32, P33), `floor_dist`
// the nearest a cloud can be and `cos_fwd` the cosine of the pixel's ray against the view direction.
bool CloudSampleOpen(float stored, float4 lin, float floor_dist, float cos_fwd) {
  if (stored <= 1.0e-5f) return true;
  const float ndc = 1.0f - saturate(stored);
  const float num = lin.z - ndc * lin.w;
  const float den = lin.x - ndc * lin.y;
  const float z = num / den;
  if (!(den != 0.0f && z > 0.0f)) return true;
  return z >= floor_dist * cos_fwd;
}

// The host pixels [begin, end) that march texel `t` covers along one axis.
uint2 CloudBlock(uint t, uint render, uint march) {
  return uint2((t * render) / march, min(((t + 1u) * render + march - 1u) / march, render));
}

// Whether some pixel or sample under march texel `t` shows. The includer defines CLOUD_DEPTH(p, s) as the main depth of
// sample `s` of host pixel `p`; `view` is (tan_half_fov_x, tan_half_fov_y, nearest cloud distance, unused).
#ifdef CLOUD_DEPTH
bool CloudTexelShows(uint2 t, uint2 march, uint2 render, uint samples, float4 lin, float4 view) {
  const uint2 bx = CloudBlock(t.x, render.x, march.x);
  const uint2 by = CloudBlock(t.y, render.y, march.y);
  [loop] for (uint y = by.x; y < by.y; ++y) {
    [loop] for (uint x = bx.x; x < bx.y; ++x) {
      const float2 uv = (float2(x, y) + 0.5f) / float2(render);
      const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f) * view.xy;
      const float cos_fwd = rsqrt(1.0f + dot(ndc, ndc));
      [loop] for (uint s = 0u; s < samples; ++s) {
        if (CloudSampleOpen(CLOUD_DEPTH(int2(x, y), s), lin, view.z, cos_fwd)) return true;
      }
    }
  }
  return false;
}
#endif

#endif  // MCLA_GPU_CLOUDS_COVER_HLSLI
