// Check of the glow variant's text transform and of the rule it writes (glow_soft.h). A program of its own: it
// needs no renderer, no ReXGlue, no compiler and no game files, and exits 0 when every check holds.
//
//   cmake --build <build dir> --target larecomp_glow_soft_test     (src/shaderpack/CMakeLists.txt)
//   <build dir>/src/shaderpack/larecomp_glow_soft_test [<folder of translated HLSL> [<folder for the results>]]
//
// Without arguments it runs on small texts made here (the lines of the shaders that the anchors look at, and
// some other lines that must stay as they are). Then it reads the helper's disc table back out of the transformed
// text and runs the same rule in C++ (a model of GlowVisibleShare, written separately from the HLSL) on a depth
// picture with an edge: the share is 1 and 0 away from the edge, a ramp of a few pixels across it, never a
// step, and the same on average at 1x, 3x and 5x (the disc is in guest pixels). With a folder of translated HLSL (the
// builder's own output, `<group>/<entry>.hlsl` files, for example shaderpack/w1/hlsl of the development PC) it also
// runs on the real shaders, and a second folder receives the transformed texts for a compile with dxc
// (-T ps_6_0 -E main -HV 2021 -spirv -fvk-use-dx-layout, and without -spirv for DXIL).

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "shaderpack/variants/glow_soft.h"

namespace sp = larecomp::shaderpack;

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAILED: %s\n", what.c_str());
  }
}

size_t Count(std::string_view text, std::string_view needle) {
  size_t count = 0;
  for (size_t at = text.find(needle); at != std::string_view::npos; at = text.find(needle, at + needle.size())) {
    ++count;
  }
  return count;
}

bool Contains(std::string_view text, std::string_view part) { return text.find(part) != std::string_view::npos; }

// ---------------------------------------------------------------------------
// Fixtures for the parts of the translated shaders the transform looks at.
// ---------------------------------------------------------------------------

struct Options {
  bool with_main = true;
  bool changed_compare = false;  // the round glow's compare is >= (not the game's)
  bool no_guard = false;         // the round glow without its z > 0 guard
  bool changed_limit = false;    // the star's limit is another constant
  bool second_tap = false;       // a second copy of the depth tap
  bool no_colour = false;        // the colour write is another one
  bool crlf = false;
};

std::string Dress(std::string body, const Options& o) {
  std::string t;
  t += "#define g_InvResolutionScale vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + 592)\n";
  t += "float4 tfetch2DLod(uint a, uint b, float2 c, float2 d, float e);\n\n";
  if (o.with_main) {
    t += "#ifndef __spirv__\n[shader(\"pixel\")]\n#endif\nvoid main(\n\tin float4 iPos : SV_Position,\n"
         "\tout float4 oC0 : SV_Target0\n)\n{\n";
  } else {
    t += "void notmain()\n{\n";
  }
  t += body;
  t += "\treturn;\n}\n";
  if (o.crlf) {
    std::string out;
    for (const char c : t) {
      if (c == '\n') out += '\r';
      out += c;
    }
    return out;
  }
  return t;
}

std::string TrailFixture(const Options& o = Options()) {
  std::string b;
  b += "\tfloat4 c254 = asfloat(uint4(0x40000000, 0xBD4CCCCD, 0x0, 0x0));\n";
  b += "\tfloat4 c255 = asfloat(uint4(0x0, 0x3BDA740E, 0xBF800000, 0x3F800000));\n\n";
  b += "\tps = clamp(rcp(r1.w), FLT_MIN, FLT_MAX);\n\tr0.w = ps;\n\tr3.xy = r0.ww * r1.yx;\n";
  const std::string tap =
      "\tr3.x = tfetch2D(DepthMapSampler_Texture2DDescriptorIndex, DepthMapSampler_SamplerDescriptorIndex, r3.yx, "
      "float2(0, 0)).x;\n";
  b += tap;
  if (o.second_tap) b += tap;
  b += "\tr0.w = saturate(-r1.z * c255.y + c255.w);\n\tps = c255.w - r0.z;\n\tr1.x = ps;\n";
  b += o.changed_compare ? "\tr1.x = r3.x >= r1.x;\n" : "\tr1.x = r3.x > r1.x;\n";
  if (o.no_guard) {
    b += "\tr1.y = 1.0;\n";
  } else {
    b += "\tps = r0.z > 0.0;\n\tr1.y = ps;\n";
  }
  b += "\tr1.x = r1.y * r1.x;\n\tp0 = r1.x == 0.0;\n";
  b += "\tif (p0)\n\t{\n\t\tr0.xy = r0.yx * c254.xx + c255.zz;\n\t}\n";
  b += "\tif (p0)\n\t{\n\t\tr2.w = r2.w * r0.w;\n\t}\n";
  if (o.no_colour) {
    b += "\tif (p0)\n\t{\n\t\toC0.xyz = saturate(r2.wwww * r2.xyzz);\n\t\toC0.w = 1.0;\n\t}\n";
  } else {
    b += "\tif (p0)\n\t{\n\t\toC0.xyz = saturate(r2.wwww * r2.xyzz + c254.yyyy);\n\t\toC0.w = 1.0;\n\t}\n";
  }
  b += "\tif (!p0)\n\t{\n\t\tps = -abs(r2.x) > 0.0;\n\t\toC0.x = ps;\n\t\toC0.y = 0.0;\n\t\toC0.z = 0.0;\n"
       "\t\toC0.w = 0.0;\n\t}\n";
  return Dress(b, o);
}

std::string StarFixture(const Options& o = Options()) {
  std::string b;
  b += "\tfloat4 c255 = asfloat(uint4(0x3F800000, 0x0, 0x0, 0x0));\n\n";
  b += "\tps = clamp(rcp(r1.w), FLT_MIN, FLT_MAX);\n\tr0.w = ps;\n\tr1.xy = r0.ww * r1.xy;\n";
  const std::string tap =
      "\tr0.w = tfetch2D(DepthMapSampler_Texture2DDescriptorIndex, DepthMapSampler_SamplerDescriptorIndex, r1.xy, "
      "float2(0, 0)).x;\n";
  b += tap;
  if (o.second_tap) b += tap;
  b += o.changed_limit ? "\tps = c255.y - r0.z;\n" : "\tps = c255.x - r0.z;\n";
  b += "\tr1.x = ps;\n\tr0.w = r1.x > r0.w;\n\tp0 = r0.w != 0.0;\n";
  b += "\tif (p0)\n\t{\n\t\tps = r2.w * r2.w;\n\t\tr1.w = ps;\n\t}\n";
  if (o.no_colour) {
    b += "\tif (p0)\n\t{\n\t\toC0.xyz = saturate(r1.zyx);\n\t\tps = saturate(r0.w * ps);\n\t\toC0.w = ps;\n\t}\n";
  } else {
    b += "\tif (p0)\n\t{\n\t\toC0.xyz = saturate(r1.zyx * r2.xyz);\n\t\tps = saturate(r0.w * ps);\n\t\toC0.w = ps;\n\t}\n";
  }
  return Dress(b, o);
}

std::string RoundFixture(const Options& o = Options()) {
  const auto tap = [](std::string_view dst, std::string_view uv) {
    return "\t" + std::string(dst) +
           " = tfetch2D(DepthMapSampler_Texture2DDescriptorIndex, DepthMapSampler_SamplerDescriptorIndex, " +
           std::string(uv) + ", float2(0, 0)).x;\n";
  };
  std::string body = "\tps = c255.w - r0.z;\n\tr0.z = ps;\n"
                     "\tr4.xyzw = r1.zzzz * c255.yzzx + r3.wzwz;\n"
                     "\tr1.xyzw = r1.zzzz * c255.wwyx + r3.zwzw;\n";
  body += tap("r1.x", "r1.xw") + tap("r1.y", "r1.zy") + tap("r1.z", "r4.yx");
  if (!o.second_tap) body += tap("r1.w", "r4.wz");
  body += tap("r0.w", "r3.zw");
  body += o.changed_compare ? "\tr0.y = r0.z >= r0.w;\n" : "\tr0.y = r0.z > r0.w;\n";
  body += "\tr0.w = r0.y * c254.x;\n\tr1.xyzw = r0.zzzz > r1.xyzw;\n\tr0.z = dot(r1.wzxy, c254.yyyy);\n"
          "\tr0.xy = r0.xz + r0.yw;\n\tr0.x = saturate(r0.y + -r0.x);\n\toC0.xy = r0.yy * r2.xy;\n";
  return Dress(body, o);
}

// ---------------------------------------------------------------------------
// The rule, as a model written here
// ---------------------------------------------------------------------------

struct Vec2 {
  double x = 0;
  double y = 0;
};

// The 24 offsets of the helper's table, read back out of the transformed text.
std::vector<Vec2> ReadTable(const std::string& hlsl) {
  std::vector<Vec2> table;
  const size_t begin = hlsl.find("kGlowDisc[24] = {");
  const size_t end = hlsl.find("};", begin);
  if (begin == std::string::npos || end == std::string::npos) return table;
  size_t at = begin;
  while (true) {
    at = hlsl.find("float2(", at);
    if (at == std::string::npos || at > end) break;
    at += 7;
    char* tail = nullptr;
    const double x = std::strtod(hlsl.c_str() + at, &tail);
    const double y = std::strtod(tail + 1, &tail);  // ", "
    table.push_back({x, y});
  }
  return table;
}

// A depth picture of one scene as the game would resolve it at the scale S: an edge at x = edge (in pixels of the
// 1280x720 screen, vertical, the scene nearer than the glow to the right of it), in texels S times finer than the
// guest's. The sampler is a point sampler: the texel the position falls in, and the texel's own centre decides.
struct Picture {
  double edge;
  int scale;
  bool Occluded(double guest_x, double /*guest_y*/) const {
    const double texel = std::floor(guest_x * scale);
    const double centre = (texel + 0.5) / scale;
    return centre > edge;
  }
};

struct Share {
  double vis = 0;     // what the sprite is multiplied by
  double share = 0;   // the share of the taps that pass
  int taps_used = 0;  // 8 when the first stage agreed, else 24
};

// A depth picture with a wall at the screen's right edge and the sampler's clamp: everything at x >= wall_from (guest pixels) is nearer than the glow,
// and a position outside the screen reads the edge texel (the depth copy of the game, sampled with clamp).
struct EdgePicture {
  double wall_from;
  int scale;
  bool Occluded(double guest_x, double /*guest_y*/) const {
    const double clamped = std::min(std::max(guest_x, 0.0), 1280.0 - 1e-9);
    const double texel = std::floor(clamped * scale);
    return (texel + 0.5) / scale >= wall_from;
  }
};

// How far outside the 1280x720 screen a position is, in guest pixels (the larger of the two axes; 0 on it).
double OutsideScreen(double x, double y) {
  return std::max({-x, x - 1280.0, -y, y - 720.0, 0.0});
}

template <class P>
double Coverage(const P& picture, double x, double y) {
  const double texel_x = x * picture.scale - 0.5;
  const double texel_y = y * picture.scale - 0.5;
  const double ix = std::floor(texel_x);
  const double iy = std::floor(texel_y);
  const double fx = texel_x - ix;
  const double fy = texel_y - iy;
  const auto visible = [&](double column, double row) {
    return picture.Occluded((column + 0.5) / picture.scale, (row + 0.5) / picture.scale) ? 0.0 : 1.0;
  };
  const double top = std::lerp(visible(ix, iy), visible(ix + 1.0, iy), fx);
  const double bottom = std::lerp(visible(ix, iy + 1.0), visible(ix + 1.0, iy + 1.0), fx);
  return std::lerp(top, bottom, fy);
}

// GlowVisibleShare of glow_soft.cpp, again: the outer 8 taps (16..23), the inner 16 only when they disagree. A tap outside the screen
// (the depth copy's sampler clamps: the Picture's own Occluded clamps) counts the less the farther outside it is (kGlowSoftEdgeFade).
template <class P>
Share Model(const std::vector<Vec2>& table, const P& picture, double centre_x, double centre_y) {
  const auto passes = [&](int i) {
    const double x = centre_x + table[i].x * sp::kGlowSoftRadius;
    const double y = centre_y + table[i].y * sp::kGlowSoftRadius;
    const double base = Coverage(picture, x, y);
    const double outside = std::min(1.0, OutsideScreen(x, y) / sp::kGlowSoftEdgeFade);
    return base + (1.0 - base) * outside;
  };
  double passed = 0.0;
  const int inner = sp::kGlowSoftTaps - sp::kGlowSoftFirstTaps;
  for (int i = inner; i < sp::kGlowSoftTaps; ++i) passed += passes(i);
  Share out;
  out.taps_used = sp::kGlowSoftFirstTaps;
  if (passed == 0.0 || passed == sp::kGlowSoftFirstTaps) {
    out.share = passed / sp::kGlowSoftFirstTaps;
    out.vis = out.share;
    return out;
  }
  for (int i = 0; i < inner; ++i) passed += passes(i);
  out.taps_used = sp::kGlowSoftTaps;
  out.share = double(passed) / sp::kGlowSoftTaps;
  const double v = std::min(1.0, out.share / sp::kGlowSoftFullShare);
  out.vis = v * v * (3.0 - 2.0 * v);
  return out;
}

void CheckRule(const std::string& transformed) {
  const std::vector<Vec2> table = ReadTable(transformed);
  Check(table.size() == size_t(sp::kGlowSoftTaps), "the helper's table has 24 offsets (read " +
                                                       std::to_string(table.size()) + ")");
  if (table.size() != size_t(sp::kGlowSoftTaps)) return;

  // The table is a Vogel disc: radius sqrt((i + 0.5) / 24), a golden angle turn per index.
  const double golden = 3.14159265358979323846 * (3.0 - std::sqrt(5.0));
  bool vogel = true;
  bool inside = true;
  for (int i = 0; i < sp::kGlowSoftTaps; ++i) {
    const double r = std::sqrt((i + 0.5) / sp::kGlowSoftTaps);
    const double want_x = r * std::cos(i * golden);
    const double want_y = r * std::sin(i * golden);
    vogel &= std::fabs(table[i].x - want_x) < 2e-6 && std::fabs(table[i].y - want_y) < 2e-6;
    inside &= std::hypot(table[i].x, table[i].y) < 1.0;
  }
  Check(vogel, "the table is the Vogel disc of 24 taps to 6 digits");
  Check(inside, "every tap lies inside the unit disc");
  Check(Contains(transformed, "* 2.5"), "the helper's disc radius is the 2.5 of glow_soft.h");
  Check(sp::kGlowSoftRadius == 2.5 && sp::kGlowSoftFullShare == 0.5, "the constants of glow_soft.h are 2.5 and 0.5");
  Check(Contains(transformed, "(2.0 / 24.0)") && Contains(transformed, "visible * visible * (3.0 - 2.0 * visible)"),
        "the helper's visibility is the smoothstep of passed * 2 / 24 (full at half)");
  Check(Contains(transformed, "passed == 0.0 || passed == 8.0"),
        "the helper stops after 8 taps when all 8 agree");
  Check(Contains(transformed, "for (int i = 16; i < 24; ++i)") && Contains(transformed, "for (int j = 0; j < 16; ++j)"),
        "the helper takes taps 16..23 first and 0..15 after");
  Check(Contains(transformed, "texel = uv * size - 0.5") && Contains(transformed, "frac(texel)"),
        "each tap keeps its position within the render texels");
  Check(sp::kGlowSoftEdgeFade == 16.0 && Contains(transformed, "(1.0 / 16.0)") && Contains(transformed, "float2(1280.0, 720.0)") &&
            Contains(transformed, "lerp(passes, 1.0, saturate("),
        "the helper blends a tap outside the screen to visible over the 16 pixels of glow_soft.h");

  // The first stage's 8 taps (16..23) are the rim, in all directions: radii from 0.8 up, no gap of more than 60
  // degrees between neighbours.
  std::vector<double> angles;
  double lowest = 1.0;
  for (int i = sp::kGlowSoftTaps - sp::kGlowSoftFirstTaps; i < sp::kGlowSoftTaps; ++i) {
    lowest = std::min(lowest, std::hypot(table[i].x, table[i].y));
    angles.push_back(std::atan2(table[i].y, table[i].x) * 180.0 / 3.14159265358979323846);
  }
  std::sort(angles.begin(), angles.end());
  double widest = 360.0 + angles.front() - angles.back();
  for (size_t i = 1; i < angles.size(); ++i) widest = std::max(widest, angles[i] - angles[i - 1]);
  Check(lowest > 0.8, "the first stage's taps are on the rim (radius above 0.8: " + std::to_string(lowest) + ")");
  Check(widest <= 60.0, "no gap of more than 60 degrees between the rim taps (" + std::to_string(widest) + ")");
  Check(sp::kGlowSoftFirstTaps == 8 && sp::kGlowSoftTaps == 24, "8 of 24 taps in the first stage");

  // A sweep of the glow's centre across a vertical edge, in steps of a twentieth of a pixel, at 1x, 3x and 5x.
  // The game's own single tap is a step: 1 then 0. The share is 1 well before the edge, 0 well after, and its
  // largest step between neighbours is a fraction of that.
  double means[3] = {};
  int index = 0;
  for (const int scale : {1, 3, 5}) {
    double previous = -1.0;
    double largest_step = 0.0;
    double ramp_begin = 1e9;
    double ramp_end = -1e9;
    bool monotone = true;
    double sum = 0.0;
    int n = 0;
    const Picture picture = {400.0, scale};
    for (double x = 390.0; x <= 410.0; x += 0.05) {
      const Share s = Model(table, picture, x, 300.5);
      if (previous >= 0.0) {
        largest_step = std::max(largest_step, std::fabs(s.vis - previous));
        monotone &= s.vis <= previous + 1e-12;
      }
      previous = s.vis;
      sum += s.vis;
      ++n;
      if (s.vis > 0.0 && s.vis < 1.0) {
        ramp_begin = std::min(ramp_begin, x);
        ramp_end = std::max(ramp_end, x);
      }
    }
    const Share before = Model(table, picture, 390.0, 300.5);
    const Share after = Model(table, picture, 410.0, 300.5);
    const std::string s = " at " + std::to_string(scale) + "x";
    Check(before.vis == 1.0 && before.taps_used == 8, "far in front of the edge the sprite is in full from 8 taps" + s);
    Check(after.vis == 0.0 && after.taps_used == 8, "far behind the edge the sprite is left out from 8 taps" + s);
    Check(monotone, "the visibility never rises while the glow moves behind the edge" + s);
    Check(largest_step <= 0.10, "no step of the visibility above 0.10 per twentieth of a pixel" + s + " (largest " +
                                    std::to_string(largest_step) + ")");
    Check(ramp_end - ramp_begin >= 1.5 && ramp_end - ramp_begin <= 5.0,
          "the ramp (from half of the disc hidden to all of it) is 1.5 to 5 pixels wide" + s + " (" +
              std::to_string(ramp_end - ramp_begin) + ")");
    std::printf("  edge sweep at %dx: ramp %.2f..%.2f px (%.2f wide), largest step %.3f, mean %.4f\n", scale,
                ramp_begin, ramp_end, ramp_end - ramp_begin, largest_step, sum / n);
    means[index] = sum / n;
    ++index;
  }
  // The disc is in guest pixels, so the average visibility is close at each render scale.
  Check(std::fabs(means[0] - means[1]) < 0.03 && std::fabs(means[1] - means[2]) < 0.03,
        "the mean visibility over the sweep is the same at 1x, 3x and 5x to 0.03");

  // Both positions select different point texels at 1x. Coverage changes by the distance moved.
  const Picture crest = {400.0, 1};
  Check(crest.Occluded(399.99, 300.5) != crest.Occluded(400.01, 300.5) &&
            std::abs(Coverage(crest, 399.99, 300.5) - 0.51) < 1e-9 &&
            std::abs(Coverage(crest, 400.01, 300.5) - 0.49) < 1e-9,
        "a tap crossing the texel boundary changes by 0.02 instead of a whole vote");

  // The game's one tap, for the record: the same sweep is one step of 1.
  {
    const Picture picture = {400.0, 3};
    double largest = 0.0;
    double previous = -1.0;
    for (double x = 390.0; x <= 410.0; x += 0.05) {
      const double single = picture.Occluded(x, 300.5) ? 0.0 : 1.0;
      if (previous >= 0.0) largest = std::max(largest, std::fabs(single - previous));
      previous = single;
    }
    Check(largest == 1.0, "the game's single tap steps by 1 across the edge (the pop)");
  }

  // The test moves a palm trunk 0.3 pixels either way with the glow 0.25 pixels inside the edge.
  // The filter keeps the sprite in a narrow brightness band.
  // A single depth tap flips it between fully visible and hidden.
  int flips = 0;
  for (const double centre : {399.75, 400.25}) {
    double low = 2.0;
    double high = -1.0;
    double single_low = 2.0;
    double single_high = -1.0;
    for (double sway = -0.3; sway <= 0.3; sway += 0.01) {
      const Share s = Model(table, Picture{400.0 + sway, 3}, centre, 300.5);
      low = std::min(low, s.vis);
      high = std::max(high, s.vis);
      const double single = Picture{400.0 + sway, 3}.Occluded(centre, 300.5) ? 0.0 : 1.0;
      single_low = std::min(single_low, single);
      single_high = std::max(single_high, single);
    }
    std::printf("  a trunk swaying 0.3 px, the glow's centre at %.2f, the edge at 400: visibility %.2f to %.2f "
                "(the game's tap %.0f to %.0f)\n",
                centre, low, high, single_low, single_high);
    Check(high - low <= 0.35, "a trunk swaying by 0.3 px changes the visibility by at most 0.35 (" +
                                  std::to_string(high - low) + ")");
    flips += single_high - single_low == 1.0 ? 1 : 0;
  }
  Check(flips >= 1, "the game's single tap flips from 1 to 0 under the same sway at one of the two places");
}

// ---------------------------------------------------------------------------
// The screen's edge: a glow whose centre is off the screen is not tested against the edge pixel
// ---------------------------------------------------------------------------

void CheckEdge(const std::string& transformed) {
  const std::vector<Vec2> table = ReadTable(transformed);
  if (table.size() != size_t(sp::kGlowSoftTaps)) return;

  // The scene at the right edge of the screen: a wall (a pole, a car's side) from x = 1270 on, nearer than the glow, which the clamped sampler repeats outside the screen.
  // The first version's glow whose centre was beyond the edge read the wall at the edge and left the whole sprite out.
  for (const int scale : {1, 3}) {
    const EdgePicture wall = {1270.0, scale};
    const std::string s = " at " + std::to_string(scale) + "x";
    // Far outside the edge (the disc 40 pixels beyond it): shown in full, from 8 taps, though the clamped edge is a wall.
    const Share far = Model(table, wall, 1320.0, 300.5);
    Check(far.vis == 1.0 && far.taps_used == 8, "a glow 40 px beyond the screen's edge is shown in full though the edge pixel is a wall" + s);
    // The game's rule on the same picture, tap by tap, says hidden (the compare against the clamped edge): the model without the blend.
    int hidden = 0;
    for (int i = 0; i < sp::kGlowSoftTaps; ++i) {
      hidden += wall.Occluded(1320.0 + table[i].x * sp::kGlowSoftRadius, 300.5 + table[i].y * sp::kGlowSoftRadius) ? 1 : 0;
    }
    Check(hidden == sp::kGlowSoftTaps, "(without the blend all 24 taps would read the wall: the first version left the glow out)" + s);
    // Inside the screen the wall is the game's compare: a glow 5 px inside the wall's face (all its taps on the wall) is hidden, 40 px in front of it shown.
    Check(Model(table, wall, 1275.0, 300.5).vis == 0.0, "a glow behind the wall on the screen is left out as before" + s);
    Check(Model(table, wall, 1230.0, 300.5).vis == 1.0, "a glow clear of the wall on the screen is shown in full" + s);
    // A sweep of the centre from 18 px inside the screen to 40 px outside, over the wall (the picture at the edge is the wall from 1270 on): the visibility
    // only rises once the centre is on the wall, never falls, takes no step above 0.35 per twentieth of a pixel, and is 1 from the fade's end.
    double previous = -1.0, largest_step = 0.0, first_full = 1e9;
    bool rises = true;
    for (double x = 1262.0; x <= 1320.0; x += 0.05) {
      const double v = Model(table, wall, x, 300.5).vis;
      if (previous >= 0.0) {
        largest_step = std::max(largest_step, std::fabs(v - previous));
        if (x > 1277.0) rises &= v >= previous - 1e-12;
      }
      if (x > 1274.0 && v >= 1.0 && first_full == 1e9) first_full = x;
      previous = v;
    }
    Check(rises, "over the wall the visibility rises with the centre's way out of the screen, never falls" + s);
    Check(largest_step <= 0.35, "no step of the visibility above 0.35 per twentieth of a pixel across the screen's edge" + s + " (largest " +
                                    std::to_string(largest_step) + ")");
    Check(first_full <= 1280.0 + sp::kGlowSoftEdgeFade + sp::kGlowSoftRadius + 0.1,
          "the glow is shown in full from its centre 16 + 2.5 px beyond the edge" + s + " (from x = " + std::to_string(first_full) + ")");
    std::printf("  glow across the right edge over a wall at 1270, %dx: shown in full from x = %.2f, largest step %.3f\n", scale, first_full, largest_step);
  }

  // The other three edges alike: a glow on, at and beyond the four edges with nothing in front of it is shown in full everywhere (the blend only raises a tap's answer:
  // it never hides what the game's compare shows).
  {
    const EdgePicture none = {1e9, 3};
    bool all_full = true;
    for (const double x : {-60.0, -10.0, 5.0, 640.0, 1275.0, 1290.0, 1340.0}) {
      for (const double y : {-60.0, -3.0, 4.0, 360.0, 716.0, 724.0, 780.0}) {
        all_full &= Model(table, none, x, y).vis == 1.0;
      }
    }
    Check(all_full, "with nothing in front of the glow the visibility is 1 at every place on, at and beyond the four edges");
  }
  // The same wall on the LEFT edge (mirrored): a glow 30 px beyond the left edge is shown in full, one on the screen behind the wall is hidden.
  {
    struct LeftWall {
      double wall_to;
      int scale;
      bool Occluded(double gx, double) const {
        const double c = std::min(std::max(gx, 0.0), 1280.0 - 1e-9);
        return (std::floor(c * scale) + 0.5) / scale <= wall_to;
      }
    };
    const LeftWall wall = {10.0, 3};
    Check(Model(table, wall, -30.0, 300.5).vis == 1.0, "a glow 30 px beyond the left edge is shown in full though the clamped edge is a wall");
    Check(Model(table, wall, 3.0, 300.5).vis == 0.0, "a glow on the screen behind the left wall is left out");
  }
}

// ---------------------------------------------------------------------------
// The checks
// ---------------------------------------------------------------------------

void CheckFails(const sp::VariantShader& shader, const std::string& text, const std::string& what,
                std::string_view expected) {
  const sp::VariantTransformResult r = sp::TransformGlowSoftHlsl(shader, text);
  Check(!r.ok && r.hlsl.empty() && Contains(r.error, expected),
        what + ": not built, and the error names '" + std::string(expected) + "' (" + r.error + ")");
}

void CheckTransformed(const sp::VariantShader& shader, const std::string& original, bool trail,
                      std::string* transformed) {
  const std::string name = std::string(shader.name);
  const sp::VariantTransformResult r = sp::TransformGlowSoftHlsl(shader, original);
  Check(r.ok && r.error.empty(), name + ": the transform succeeds (" + r.error + ")");
  if (!r.ok) return;
  *transformed = r.hlsl;
  const std::string& t = r.hlsl;
  Check(Count(t, "GlowVisibleShare(") == 2, name + ": the helper is defined once and called once");
  Check(Count(t, "glowShare") == 3, name + ": the share is made, tested and multiplied in once each");
  Check(Count(t, "tfetch2D(DepthMapSampler") == 0, name + ": no depth tap of the game's is left");
  Check(Count(t, "GatherRed(") == 1 && Contains(t, "limit > depth") &&
            Contains(t, "lerp(lerp(pass.w, pass.z, weight.x), lerp(pass.x, pass.y, weight.x), weight.y)"),
        name + " compares the four depths before interpolating in gather order");
  Check(Count(t, "-1.0e20 : 1.0e20;") == 1, name + ": the compare's register gets the share's answer");
  Check(Contains(t, trail ? "oC0.xyz = saturate(r2.wwww * r2.xyzz + c254.yyyy) * glowShare;"
                          : "oC0.xyz = saturate(r1.zyx * r2.xyz) * glowShare;"),
        name + ": the colour write is the game's times the share");
  Check(trail ? Contains(t, "r3.yx, c255.w - r0.z, r0.z > 0.0, false);")
              : Contains(t, "r1.xy, c255.x - r0.z, true, true);"),
        name + ": the call has the limit, the guard and the compare's strictness of its shader");
  Check(Contains(t, "oC0.w = " + std::string(trail ? "1.0;" : "ps;")), name + ": the alpha write is the game's");
  // The helper stands before main, and main is still there once.
  const size_t helper = t.find("float GlowVisibleShare(");
  const size_t main_at = t.find("void main(");
  Check(helper != std::string::npos && main_at != std::string::npos && helper < main_at && Count(t, "void main(") == 1,
        name + ": the helper stands before main");
  // Everything of the original is still there but the replaced lines: the length grew by the helper and the edits.
  Check(t.size() > original.size(), name + ": the text is longer than the original");
  // Both line ending conventions give one result.
  Options crlf;
  crlf.crlf = true;
  const sp::VariantTransformResult w = sp::TransformGlowSoftHlsl(shader, trail ? TrailFixture(crlf) : StarFixture(crlf));
  Check(w.ok && w.hlsl == r.hlsl, name + ": CRLF and LF texts give one result");
  // The input is not touched.
  const std::string copy = original;
  (void)sp::TransformGlowSoftHlsl(shader, original);
  Check(original == copy, name + ": the input is not changed");
}

void CheckFixtures() {
  std::string trail_text;
  std::string star_text;
  CheckTransformed(sp::kGlowSoftTrail, TrailFixture(), true, &trail_text);
  CheckTransformed(sp::kGlowSoftStar, StarFixture(), false, &star_text);
  Check(trail_text != star_text, "the two shaders give different texts");

  const sp::VariantTransformResult round = sp::TransformGlowSoftHlsl(sp::kGlowSoftRound, RoundFixture());
  Check(round.ok && Count(round.hlsl, "GlowDepthCoverage(") == 6 &&
            Contains(round.hlsl, "r0.w = GlowDepthCoverage(glowDepth, glowSampler, glowDepthSize, r3.zw, r0.z, true,") &&
            !Contains(round.hlsl, "r0.zzzz > r1.xyzw") && !Contains(round.hlsl, "r0.z > r0.w"),
        "the round seed filters its centre and four rim comparisons");
  Check(Contains(round.hlsl, "r0.w = r0.y * c254.x;") && Contains(round.hlsl, "dot(r1.wzxy, c254.yyyy)") &&
            Contains(round.hlsl, "r0.x = saturate(r0.y + -r0.x);"),
        "the round seed keeps its centre and rim weights and radius calculation");

  // The anchors: each edit that does not match leaves the variant out.
  Options o;
  o.with_main = false;
  CheckFails(sp::kGlowSoftTrail, TrailFixture(o), "round glow without main", "pixel shader main");
  CheckFails(sp::kGlowSoftStar, StarFixture(o), "star without main", "pixel shader main");
  o = Options();
  o.changed_compare = true;
  CheckFails(sp::kGlowSoftTrail, TrailFixture(o), "a compare of another kind", "compare with 1 - TexCoord0.z");
  CheckFails(sp::kGlowSoftRound, RoundFixture(o), "a different round seed centre test", "centre compare");
  o = Options();
  o.no_guard = true;
  CheckFails(sp::kGlowSoftTrail, TrailFixture(o), "no z > 0 guard", "guard");
  o = Options();
  o.changed_limit = true;
  CheckFails(sp::kGlowSoftStar, StarFixture(o), "another limit constant", "compare with 1 - c255.x");
  o = Options();
  o.second_tap = true;
  CheckFails(sp::kGlowSoftTrail, TrailFixture(o), "two depth taps in the round glow", "found 2 times");
  CheckFails(sp::kGlowSoftStar, StarFixture(o), "two depth taps in the star", "found 2 times");
  CheckFails(sp::kGlowSoftRound, RoundFixture(o), "a missing round seed tap", "five taps");
  o = Options();
  o.no_colour = true;
  CheckFails(sp::kGlowSoftTrail, TrailFixture(o), "another colour write in the round glow", "colour write");
  CheckFails(sp::kGlowSoftStar, StarFixture(o), "another colour write in the star", "colour write");
  // A shader of another name, and the swapped fixtures (each text is only for its own shader).
  CheckFails({"xstar_glow__PSGlowNoTaps", 0}, TrailFixture(), "another glow shader", "not one of the glow sprites");
  CheckFails(sp::kGlowSoftStar, TrailFixture(), "the round glow's text given as the star", "the star's depth tap");
  CheckFails(sp::kGlowSoftTrail, StarFixture(), "the star's text given as the round glow", "round glow's depth tap");
  CheckFails(sp::kGlowSoftTrail, "", "an empty text", "found 0 times");

  // The variant's definition.
  static_assert(sp::kFeatureGlowSoft == 4);
  const sp::VariantDef def = sp::MakeGlowSoftVariant();
  Check(def.feature == sp::kFeatureGlowSoft && def.name == "glow_soft" && def.pixel_shaders.size() == 3 &&
            def.vertex_shaders.empty() && def.needs_rpf && def.transform,
        "the definition has three pixel shaders, the RPF and a transform");
  Check(def.version == sp::kGlowSoftVariantVersion && def.version >= 1, "the definition carries the version");
  Check(def.pixel_shaders[0].name == "xstar_glow__PSTrailSeedRT" && def.pixel_shaders[0].key == 0xF6A55A0E0E26E0BBull &&
            def.pixel_shaders[1].name == "xstar_glow__PSSeedRT1" && def.pixel_shaders[1].key == 0x92CAA8C0D85D8EC2ull &&
            def.pixel_shaders[2].name == "xstar_glow__PSGlowSeedRT" && def.pixel_shaders[2].key == 0xB2BE9BE7339A92A7ull,
        "the identities are the census's");
  Check(sp::kFeatureGlowSoft < sp::kMaxFeatures && sp::kFeatureGlowSoft > sp::kFeatureBloomGauss &&
            sp::kFeatureGlowSoft != sp::kFeatureEnvMap && sp::kFeatureGlowSoft != sp::kFeatureShadowFilter,
        "feature 4 is in the word and is neither the env map's nor the shadow filter's");

  CheckRule(trail_text);
  CheckEdge(trail_text);
}

// ---------------------------------------------------------------------------
// The game's own files (optional)
// ---------------------------------------------------------------------------

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

void CheckGameFiles(const std::filesystem::path& folder, const std::filesystem::path& results) {
  for (const sp::VariantShader& shader : {sp::kGlowSoftTrail, sp::kGlowSoftStar, sp::kGlowSoftRound}) {
    std::filesystem::path found;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(folder)) {
      if (entry.is_regular_file() && entry.path().filename().string() == std::string(shader.name) + ".hlsl") {
        found = entry.path();
      }
    }
    Check(!found.empty(), "game file " + std::string(shader.name) + ".hlsl is in the folder");
    if (found.empty()) continue;
    const sp::VariantTransformResult result = sp::TransformGlowSoftHlsl(shader, ReadFile(found));
    Check(result.ok, "game file " + found.string() + ": " + result.error);
    if (!result.ok) continue;
    std::printf("game file %s: edited, %zu bytes\n", std::string(shader.name).c_str(), result.hlsl.size());
    if (!results.empty()) {
      std::filesystem::create_directories(results);
      std::ofstream(results / (std::string(shader.name) + ".hlsl"), std::ios::binary) << result.hlsl;
    }
  }
  if (!results.empty()) std::printf("the transformed shaders are in %s\n", results.string().c_str());
}

}  // namespace

int main(int argc, char** argv) {
  CheckFixtures();
  if (argc > 1) {
    CheckGameFiles(argv[1], argc > 2 ? std::filesystem::path(argv[2]) : std::filesystem::path());
  }
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
