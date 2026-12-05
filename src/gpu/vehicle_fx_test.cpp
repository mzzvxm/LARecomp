// Check of the car light effects' geometry and hand-off (vehicle_fx.h). A program of its own: no ReXGlue, no guest,
// no renderer; exit 0 when every check holds.
//
//   cmake --build <dir> --target larecomp_vehicle_fx_test, then run src/gpu/larecomp_vehicle_fx_test

#include <cmath>
#include <cstdio>
#include <limits>

#include "vehicle_fx.h"

using namespace larecomp::gpu::vehicle_fx;

namespace {

int g_checks = 0;
int g_failed = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    ++g_failed;
    std::printf("FAIL: %s\n", what);
  }
}

bool Near(double a, double b) { return std::fabs(a - b) < 1e-5; }

// The car sits at the origin of the world, clip space is the world's, the camera is far down +z.
View Plain() {
  View v;
  for (int i = 0; i < 4; ++i) v.body[i][i] = v.view_projection[i][i] = 1;
  v.eye[2] = 100;
  v.right[0] = 1;
  v.up[1] = 1;
  return v;
}

}  // namespace

int main() {
  Pose pose;
  const Vec3 same = Place(pose, {1, 2, 3});
  Check(Near(same[0], 1) && Near(same[1], 2) && Near(same[2], 3), "no pose, no change");
  pose.pivot = {1, 0, 0};
  pose.scale = {2, 3, 1};
  pose.offset = {0, 0, 5};
  const Vec3 scaled = Place(pose, {2, 1, 0});
  Check(Near(scaled[0], 3) && Near(scaled[1], 3) && Near(scaled[2], 5), "scale about the pivot, then offset");
  const Vec3 fixed = Place(Pose{{1, 2, 3}, {0, 0, 0}, {}, {{{0, 1, 0}, {-1, 0, 0}, {0, 0, 1}}}}, {9, 9, 9});
  Check(Near(fixed[0], 1) && Near(fixed[1], 2) && Near(fixed[2], 3), "the pivot is the fixed point");
  Pose turned;
  turned.turn = {{{0, 1, 0}, {-1, 0, 0}, {0, 0, 1}}};
  const Vec3 quarter = Place(turned, {1, 0, 0});
  Check(Near(quarter[0], 0) && Near(quarter[1], 1), "rows are where the axes go");

  Asset asset;
  asset.pictures.resize(2);
  asset.shapes.push_back({{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {{0, 0}, {1, 0}, {0, 1}}, {0, 1, 2}});
  Parts parts;
  parts.meshes.push_back({});
  parts.meshes[0].colour = {1, 1, 1};
  parts.meshes[0].uv_offset[1] = 0.25f;

  Geometry out;
  View view = Plain();
  Build(asset, parts, view, out);
  Check(out.Count() == 3, "a face seen from its front");
  Check(out.batches.size() == 1 && out.batches[0].repeat, "meshes repeat their picture");
  Check(Near(out.batches[0].vertices[1].position[0], 1) && Near(out.batches[0].vertices[1].position[3], 1), "projected");
  Check(Near(out.batches[0].vertices[2].uv[1], 1.25), "scrolled");

  out.Clear();
  view.eye[2] = -100;
  Build(asset, parts, view, out);
  Check(out.Count() == 0, "not from its back");
  parts.meshes[0].both_sides = true;
  Build(asset, parts, view, out);
  Check(out.Count() == 3, "unless both sides show");

  out.Clear();
  view.eye[2] = 100;
  parts.meshes[0].both_sides = false;
  parts.meshes[0].pose.scale = {-1, 1, 1};
  Build(asset, parts, view, out);
  Check(out.Count() == 3, "a mirrored shape keeps its front");

  out.Clear();
  parts.meshes[0].colour = {0, 0, 0};
  Build(asset, parts, view, out);
  parts.meshes[0].colour = {1, std::numeric_limits<float>::quiet_NaN(), 1};
  Build(asset, parts, view, out);
  Check(out.Count() == 0, "no light, nothing drawn");

  parts.meshes[0] = {};
  parts.meshes[0].shape = 7;
  parts.meshes[0].colour = {1, 1, 1};
  Build(asset, parts, view, out);
  Check(out.Count() == 0, "a shape that is not there");

  parts = {};
  parts.sprites.push_back({1, {0, 0, 2}, 0.5f, 0.25f, {2, 2, 2}});
  Build(asset, parts, view, out);
  Check(out.Count() == 6, "a sprite is two triangles");
  bool found = false;
  for (const Batch& b : out.batches)
    for (const OutVertex& v : b.vertices) {
      Check(!b.repeat && b.picture == 1, "sprites stop at their picture's edge");
      Check(Near(std::fabs(v.position[0]), 0.5) && Near(std::fabs(v.position[1]), 0.25) && Near(v.position[2], 2), "size");
      if (v.position[0] < 0 && v.position[1] > 0) found = Near(v.uv[0], 0) && Near(v.uv[1], 0);
    }
  Check(found, "the picture's top left is the sprite's");

  out.Clear();
  view.ndc_scale[1] = -1;
  view.ndc_offset[0] = 0.5f;
  Build(asset, parts, view, out);
  Check(out.Count() == 6, "again");
  for (const Batch& b : out.batches)
    for (const OutVertex& v : b.vertices)
      Check(Near(std::fabs(v.position[0] - 0.5f), 0.5) && Near(std::fabs(v.position[1]), 0.25), "viewport");

  Feed feed;
  Feed::Car car;
  Check(!feed.Take(&car, 10.0), "nothing published");
  feed.Publish(std::make_shared<const Asset>(asset), parts, 10.0);
  Check(feed.Take(&car, 10.4) && car.parts.sprites.size() == 1, "fresh");
  Check(!feed.Take(&car, 10.6), "old");
  Check(!feed.RendererDrawing(10.0), "the renderer has said nothing");
  feed.RendererDraws(10.0);
  Check(feed.RendererDrawing(10.4) && !feed.RendererDrawing(10.6), "and its word ages too");

  std::printf("%s %d checks, %d failed\n", g_failed ? "FAIL" : "PASS", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
