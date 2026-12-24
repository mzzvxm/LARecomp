// Checks picture_shape.h without the game (exit 0 = passed):
//   cmake --build <build dir> --target larecomp_picture_shape_test, then run
//   <build dir>/larecomp_picture_shape_test.
//
// A ball is drawn the way the game draws one into its 16:9 image for a window of some shape, and has to come out
// round.

#include "picture_shape.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace mf = mc::frame;

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const std::string& what) {
  ++g_checks;
  if (ok) return;
  ++g_failed;
  std::printf("FAILED: %s\n", what.c_str());
}

constexpr uint32_t kW = 1280, kH = 720;
constexpr double kRadius = 0.3;  // of half the height of the 16:9 view

struct Image {
  uint32_t w = 0, h = 0;
  size_t pitch = 0;
  std::vector<uint8_t> data;
};

// The game's image for a window of `aspect`, a white ball at the middle on grey, alpha 255. The view is Hor+ when
// wide and Vert+ when tall. The bytes between the rows are 0xEE.
Image Draw(double aspect) {
  Image image{kW, kH, size_t(kW) * 4 + 64, {}};
  image.data.assign(image.pitch * kH, 0xEE);
  const double half_y = mf::VertPlusTan(aspect);  // the 16:9 view's half height is 1
  const double half_x = half_y * aspect;
  for (uint32_t y = 0; y < kH; ++y) {
    for (uint32_t x = 0; x < kW; ++x) {
      const double vx = ((x + 0.5) / kW * 2.0 - 1.0) * half_x, vy = ((y + 0.5) / kH * 2.0 - 1.0) * half_y;
      const uint8_t v = std::hypot(vx, vy) < kRadius ? 255 : 64;
      uint8_t* p = image.data.data() + y * image.pitch + size_t(x) * 4;
      p[0] = p[1] = p[2] = v;
      p[3] = 255;
    }
  }
  return image;
}

// The ball's extent in pixels, across and down, through the middle.
void Ball(const uint8_t* data, uint32_t w, uint32_t h, size_t pitch, double* across, double* down) {
  *across = *down = 0.0;
  for (uint32_t x = 0; x < w; ++x) *across += data[size_t(h / 2) * pitch + size_t(x) * 4] > 160;
  for (uint32_t y = 0; y < h; ++y) *down += data[size_t(y) * pitch + size_t(w / 2) * 4] > 160;
}

void TestShapes() {
  struct Case { const char* name; double aspect; uint32_t w, h; };
  const Case cases[] = {
      {"16:10", 1.6, 1280, 800},           {"4:3", 4.0 / 3.0, 1280, 960},     {"5:4", 1.25, 1280, 1024},
      {"21:9", mf::kAspect21x9, 1707, 720}, {"32:9", mf::kAspect32x9, 2560, 720}, {"9:16", mf::kAspectMin, 1280, 2276},
  };
  const double ball_16x9 = kRadius * kH;
  for (const Case& c : cases) {
    const std::string name(c.name);
    Image image = Draw(c.aspect);
    double across = 0, down = 0;
    Ball(image.data.data(), kW, kH, image.pitch, &across, &down);
    Check(std::fabs(across / down - 1.0) > 0.05, name + ": the game's image has the ball out of shape");

    mf::PictureSize size;
    const std::vector<uint8_t> shaped = mf::ToShape(image.data.data(), kW, kH, image.pitch, c.aspect, &size);
    Check(size.w == c.w && size.h == c.h, name + ": the exported picture's size");
    Check(shaped.size() == size_t(size.w) * size.h * 4, name + ": rows packed");
    Ball(shaped.data(), size.w, size.h, size_t(size.w) * 4, &across, &down);
    Check(std::fabs(across - down) <= 2.0, name + ": the ball is round in the exported picture");
    bool opaque = true;
    for (size_t i = 3; i < shaped.size(); i += 4) opaque = opaque && shaped[i] == 255;
    Check(opaque, name + ": the alpha stays 255");

    Check(mf::FillWith16x9(image.data.data(), kW, kH, image.pitch, c.aspect), name + ": the photo is changed");
    Ball(image.data.data(), kW, kH, image.pitch, &across, &down);
    Check(std::fabs(across - down) <= 2.0, name + ": the ball is round in the game's photo");
    Check(std::fabs(down - ball_16x9) <= 2.0, name + ": the photo has the view of a 16:9 window");
    bool gaps = true;
    for (uint32_t y = 0; y < kH; ++y)
      for (size_t x = size_t(kW) * 4; x < image.pitch; ++x) gaps = gaps && image.data[y * image.pitch + x] == 0xEE;
    Check(gaps, name + ": nothing is written between the rows");
  }
}

void TestUntouched() {
  Image image = Draw(mf::kAspect16x9);
  const std::vector<uint8_t> before = image.data;
  mf::PictureSize size;
  for (const double aspect : {mf::kAspect16x9, 0.0}) {
    Check(mf::ToShape(image.data.data(), kW, kH, image.pitch, aspect, &size).empty() && size.w == kW && size.h == kH,
          "16:9: the exported picture is the source");
    Check(!mf::FillWith16x9(image.data.data(), kW, kH, image.pitch, aspect) && image.data == before,
          "16:9: the photo is untouched");
  }
  Check(mf::ToShape(nullptr, kW, kH, kW * 4, 1.6, &size).empty(), "no picture");
  Check(!mf::FillWith16x9(nullptr, kW, kH, kW * 4, 1.6), "no photo");
  Check(!mf::FillWith16x9(image.data.data(), kW, kH, kW * 4 - 1, 1.6) && image.data == before, "a pitch too short");
}

// A flat colour stays that colour everywhere, the edges too.
void TestFlat() {
  std::vector<uint8_t> flat(size_t(64) * 36 * 4);
  for (size_t i = 0; i < flat.size(); ++i) flat[i] = uint8_t(10 + 60 * (i % 4));
  const std::vector<uint8_t> before = flat;
  for (const double aspect : {4.0 / 3.0, 32.0 / 9.0}) {
    mf::PictureSize size;
    const auto out = mf::ToShape(flat.data(), 64, 36, 64 * 4, aspect, &size);
    bool same = !out.empty();
    for (size_t i = 0; i < out.size(); ++i) same = same && out[i] == before[i % 4];
    Check(same, "a flat picture stays flat when exported");
    Check(mf::FillWith16x9(flat.data(), 64, 36, 64 * 4, aspect) && flat == before, "a flat photo stays flat");
  }
}

}  // namespace

int main() {
  TestShapes();
  TestUntouched();
  TestFlat();
  std::printf("picture_shape_test: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
