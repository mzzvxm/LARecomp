// MCLA GPU renderer -- the lamps' light at a pixel, for the contact shadows' share of the sun (contact_lamps.h has the story and
// the image's layout; contact_lamps_test.cpp compiles the share below as C++).
#ifndef LARECOMP_CONTACT_LAMPS_HLSLI
#define LARECOMP_CONTACT_LAMPS_HLSLI

// The sun's share of one channel of the light that falls on a pixel: the ambient, the sun as far as it is seen, the lamps.
float ContactSunShare(float ambient, float sunlit, float lamps) {
  float all = ambient + sunlit + lamps;
  return all > 1.0e-6f ? sunlit / all : 0.0f;
}

#ifndef CONTACT_LAMPS_SHARE_ONLY
#include "light_laws.hlsli"

float4 ContactLampTexel(uint image, int x, int y) {
  return g_textures[BindlessTexture2DIndex(image)].Load(int3(x, y, 0));
}

// The light of the frame's lamps at the view-space point `pc` with the view-space unit normal `n`; `image` is the slot of the
// image contact_lamps.h describes.
float3 ContactLampLight(uint image, float3 pc, float3 n) {
  const float3 right = ContactLampTexel(image, 0, 1).xyz;
  const float3 up = ContactLampTexel(image, 1, 1).xyz;
  const float3 forward = ContactLampTexel(image, 2, 1).xyz;
  const float3 sp = pc.x * right + pc.y * up + pc.z * forward;  // in the world's axes, from the camera
  const float3 sn = n.x * right + n.y * up + n.z * forward;
  float3 total = float3(0.0f, 0.0f, 0.0f);
  [loop] for (int i = 0; i < 12; ++i) {  // contact_lamps.h kMaxLamps
    const int row = 2 + 2 * i;
    if (ContactLampTexel(image, 3, row).x == 0.0f) break;
    const float4 a = ContactLampTexel(image, 0, row);
    const float4 b = ContactLampTexel(image, 1, row);
    const float4 c = ContactLampTexel(image, 2, row);
    const float4 d = ContactLampTexel(image, 0, row + 1);
    LlLight l = (LlLight)0;
    l.pos = a.xyz;
    l.range = a.w;
    l.dir = b.xyz;
    l.cos_outer = b.w;
    l.color = c.xyz;
    l.cos_inner = c.w;
    l.law = uint(d.x);
    l.law_a = d.y;
    l.flags = uint(d.z) << 4;  // the headlight shoulder (LlHeadlightScale)
    total += LlLightTerm(l, sp, sn, 1.0f);
  }
  return total;
}
#endif
#endif
