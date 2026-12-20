// MCLA GPU renderer -- the player's windows and the city's sun trace: the decision (city_rt_shadow_cs.hlsl, city_rt_pane_rules.h).
//
// The player's glass is drawn blended after the world and writes the main depth (its G-buffer planes are cleared to no data): at a window pixel the depth image holds the pane itself, with the cabin and the driver behind it. The sun's ray from such a
// point meets the car's own roof and pillars and the buildings beside it, and the traced term is then multiplied onto the window, where the picture shows a flat tint over an interior it
// hides (straight bands on the glass, in the pause menu and the photo mode). A vehicle pixel is the cabin's behind a window when
//   - the camera is outside the player's car (the host tells: city_rt_pane_rules.h CabinFrameUsable): from the cockpit the windows are in front of the road, and what is seen through them is outside,
//   - the pixel's surface lies inside the player's car's own box (its centre, half sizes and rotation: the body's axes in view space), padded a little: another car seen through the windows,
//     the road and the buildings lie outside it, and
//   - the nearest part of the player's car on the primary ray through the pixel, no further than the pixel's own depth plus the slack, is a window (the instance table's see-through flag, set
//     from the draw's pixel shader: lamp lenses and the opaque glass are no window).
// Such a pixel is not traced. The box is the union of the car's parts' mesh boxes, so how far behind the pane a pixel can be is bounded by the car's own size, and the driver (not in the
// structures) is in it. The box test comes first: the primary ray is cast only for a pixel that is inside the box.
//
// The includer defines PaneCast (the nearest part of the player's car on a ray: a ray query in the shader, a stub in the tests) after this file, and CAR_RT_FLAG_SEE_THROUGH before it.
// Written in the subset of HLSL that C++ reads too: city_rt_pane_test.cpp compiles this text as C++ (hlsl_cpp_shim.h) against the twin in city_rt_pane_rules.h, and
// city_rt_pane_warp_test.cpp runs it as a compute shader on the D3D12 software adapter.

#ifndef CITY_RT_PANE_HLSLI
#define CITY_RT_PANE_HLSLI

#ifndef CAR_RT_FLAG_SEE_THROUGH
#error "define CAR_RT_FLAG_SEE_THROUGH (hlsl/car_rt_common.hlsli) before including city_rt_pane.hlsli"
#endif

// city_rt_pane_rules.h has the same numbers (the test compares them); the first three are the glass reflection pass's (car_glass_rules.h, hlsl/car_rt_refl_glass.hlsli).
static const float kPaneTMin = 0.001;       // the primary ray starts this far from the camera
static const float kPaneSlack = 0.02;       // m: the pane may be this far behind the pixel's depth ...
static const float kPaneSlackRel = 0.01;    // ... plus this share of it (the depth is stored in a float and read at a texel)
static const float kPaneBoxPad = 0.05;      // m: the player's box is this much larger for the pixel's surface (the depth's own error)

// The nearest part of the player's car that a ray met: `hit` false where it met none (the other members are then not meaningful); `t` the distance along the ray; `flags` the instance table's flags word.
struct PaneHit
{
    bool hit;
    float t;
    uint flags;
};

// The includer's: the nearest part of the player's car (body, glass) on the ray from the camera, from tmin to tmax, along `direction` (its z is 1, so a distance is a view depth).
PaneHit PaneCast(float3 direction, float tmin, float tmax);

// The player's car's own box: its centre, half the size along each of its axes, and the quaternion (x, y, z, w) that turns its axes into view space.
struct PaneFrame
{
    float3 centre;
    float3 half_size;
    float4 rotation;
};

// How far the primary ray is cast for a pixel at depth t: a window at the depth or nearer is the nearest thing there.
float PaneReach(float t)
{
    return t * (1.0 + kPaneSlackRel) + kPaneSlack;
}

// A signed 16 bit value in the low half of `bits`, as a number from -1 to 1.
float PaneSnorm16(uint bits)
{
    int value = int(bits & 0xFFFFu);
    if (value >= 32768)
    {
        value -= 65536;
    }
    return max(float(value) / 32767.0, -1.0);
}

// The frame from the push block's words (city_rt_pane_rules.h Pack): `centre_half_x` the centre and the first half size, `words` the other two half sizes as float bits and the quaternion's
// x and y, z and w as 16 bit pairs.
PaneFrame PaneFrameFromWords(float4 centre_half_x, uint4 words)
{
    PaneFrame frame;
    frame.centre = float3(centre_half_x.x, centre_half_x.y, centre_half_x.z);
    frame.half_size = float3(centre_half_x.w, asfloat(words.x), asfloat(words.y));
    const float qx = PaneSnorm16(words.z);
    const float qy = PaneSnorm16(words.z >> 16);
    const float qz = PaneSnorm16(words.w);
    const float qw = PaneSnorm16(words.w >> 16);
    const float inverse = 1.0 / sqrt(qx * qx + qy * qy + qz * qz + qw * qw);
    frame.rotation = float4(qx * inverse, qy * inverse, qz * inverse, qw * inverse);
    return frame;
}

// The point (view space) in the car's own axes, from the car's centre: the rotation's inverse applied to the offset.
float3 PaneToCar(PaneFrame frame, float3 p)
{
    const float3 offset = p - frame.centre;
    const float3 u = float3(-frame.rotation.x, -frame.rotation.y, -frame.rotation.z);
    return offset + 2.0 * cross(u, cross(u, offset) + frame.rotation.w * offset);
}

// Whether the point (view space) lies inside the car's box, padded.
bool PaneInFrame(float3 p, PaneFrame frame)
{
    const float3 local = PaneToCar(frame, p);
    return abs(local.x) <= frame.half_size.x + kPaneBoxPad && abs(local.y) <= frame.half_size.y + kPaneBoxPad && abs(local.z) <= frame.half_size.z + kPaneBoxPad;
}

// The pixel's position in the picture, 0 to 1 on each axis (y down): the pixel's centre moved by the frame's jitter, over the image's size (the depth image's own sampling, ao_common.hlsli AoViewPos).
float2 PaneUv(float2 centre, float2 size, float2 jitter)
{
    return (centre + jitter) / size;
}

// The view-space position of the pixel at distance t: the surface the depth image holds.
float3 PaneViewPoint(float2 centre, float2 size, float2 jitter, float2 tan_half, float t)
{
    const float2 uv = PaneUv(centre, size, jitter);
    return float3((uv.x * 2.0 - 1.0) * tan_half.x * t, (1.0 - uv.y * 2.0) * tan_half.y * t, t);
}

// The direction of the primary ray through the pixel (z is 1).
float3 PaneRayDirection(float2 centre, float2 size, float2 jitter, float2 tan_half)
{
    const float2 uv = PaneUv(centre, size, jitter);
    return float3((uv.x * 2.0 - 1.0) * tan_half.x, (1.0 - uv.y * 2.0) * tan_half.y, 1.0);
}

// Whether the vehicle pixel whose centre is `centre` (in pixels of an image `size` wide and high), at depth t, is the cabin behind a window: not traced. `usable`: the camera is outside the player's
// car and its box is known (the push's flag).
bool PaneSeenThrough(bool usable, PaneFrame frame, float2 centre, float2 size, float2 jitter, float2 tan_half, float t)
{
    if (!usable)
    {
        return false;
    }
    if (!PaneInFrame(PaneViewPoint(centre, size, jitter, tan_half, t), frame))
    {
        return false;
    }
    const PaneHit found = PaneCast(PaneRayDirection(centre, size, jitter, tan_half), kPaneTMin, PaneReach(t));
    return found.hit && (found.flags & CAR_RT_FLAG_SEE_THROUGH) != 0u && found.t >= kPaneTMin && found.t <= PaneReach(t);
}

#endif
