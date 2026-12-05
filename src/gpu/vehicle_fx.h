#pragma once
// ===========================================================================
// Light effects fixed to a car: what is drawn, its geometry, and the hand-off from the game thread to the renderer.
// ===========================================================================
// A mod declares effects for its car in data (modloader/features/mod_rig_visuals.h): meshes and camera facing
// sprites, textured, added to the scene's HDR colour with the scene's depth: exhaust flames, glows, light strips.
// The game thread evaluates the mod's expressions for the player's car every update and publishes where each part
// is and how bright; the renderer (vehicle_fx_pass.h) only places them with the frame's own car and camera.
//
// Everything is in the car's own space (x right, y up, z back). A part's point p goes to
//     pivot + ((p - pivot) * scale + offset) turned by `turn`
//
// Pure: no guest, no renderer, no SDK. vehicle_fx_test.cpp checks it.
// ===========================================================================

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace larecomp::gpu::vehicle_fx {

using Vec3 = std::array<float, 3>;
using Basis = std::array<Vec3, 3>;  // rows; a vector on the left

struct Picture {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> rgba;  // top row first
  bool Whole() const { return width != 0 && height != 0 && rgba.size() == size_t(width) * height * 4; }
};

struct Shape {
  std::vector<Vec3> positions;
  std::vector<std::array<float, 2>> uvs;  // one a position
  std::vector<uint32_t> indices;          // triangles, counter clockwise seen from their front
};

// What never changes after loading.
struct Asset {
  std::string name;  // mod and car, for logs
  std::vector<Picture> pictures;
  std::vector<Shape> shapes;
};

struct Pose {
  Vec3 pivot{};
  Vec3 scale{1, 1, 1};
  Vec3 offset{};
  Basis turn{{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
};

inline Vec3 Place(const Pose& pose, const Vec3& p) {
  Vec3 q, out;
  for (int k = 0; k < 3; ++k) q[k] = (p[k] - pose.pivot[k]) * pose.scale[k] + pose.offset[k];
  for (int k = 0; k < 3; ++k) out[k] = pose.pivot[k] + q[0] * pose.turn[0][k] + q[1] * pose.turn[1][k] + q[2] * pose.turn[2][k];
  return out;
}

struct MeshDraw {
  uint32_t shape = 0, picture = 0;
  Pose pose;
  Vec3 colour{};  // HDR, already times the intensity
  float uv_offset[2] = {};
  bool both_sides = false;
};

struct SpriteDraw {
  uint32_t picture = 0;
  Vec3 centre{};  // car space
  float half_width = 0, half_height = 0;
  Vec3 colour{};
};

// One update of a car's effects.
struct Parts {
  std::vector<MeshDraw> meshes;
  std::vector<SpriteDraw> sprites;
  bool Empty() const { return meshes.empty() && sprites.empty(); }
};

// ── geometry ─────────────────────────────────────────────────────────

struct OutVertex {
  float position[4];  // host clip space
  float uv[2];
  float colour[3];
};
static_assert(sizeof(OutVertex) == 36);

struct View {
  double body[4][4] = {};             // car space -> world, row vectors
  double view_projection[4][4] = {};  // world -> the game's clip space
  double eye[3] = {};
  double right[3] = {}, up[3] = {};   // the camera's, in the world
  float ndc_scale[3] = {1, 1, 1};
  float ndc_offset[3] = {};           // with the frame's jitter
};

// A triangle list drawn with one picture: meshes repeat it, sprites stop at its edge.
struct Batch {
  uint32_t picture = 0;
  bool repeat = false;
  std::vector<OutVertex> vertices;
};

struct Geometry {
  std::vector<Batch> batches;

  void Clear() {
    for (Batch& b : batches) b.vertices.clear();
  }
  std::vector<OutVertex>& Of(uint32_t picture, bool repeat) {
    for (Batch& b : batches)
      if (b.picture == picture && b.repeat == repeat) return b.vertices;
    batches.push_back({picture, repeat, {}});
    return batches.back().vertices;
  }
  size_t Count() const {
    size_t n = 0;
    for (const Batch& b : batches) n += b.vertices.size();
    return n;
  }
};

namespace detail {

inline void World(const View& v, const Vec3& p, double out[3]) {
  for (int k = 0; k < 3; ++k) out[k] = p[0] * v.body[0][k] + p[1] * v.body[1][k] + p[2] * v.body[2][k] + v.body[3][k];
}

inline OutVertex Project(const View& v, const double w[3], float u, float t, const Vec3& colour) {
  double clip[4];
  for (int k = 0; k < 4; ++k)
    clip[k] = w[0] * v.view_projection[0][k] + w[1] * v.view_projection[1][k] + w[2] * v.view_projection[2][k] +
              v.view_projection[3][k];
  OutVertex o;
  for (int k = 0; k < 3; ++k) o.position[k] = float(clip[k] * v.ndc_scale[k] + clip[3] * v.ndc_offset[k]);
  o.position[3] = float(clip[3]);
  o.uv[0] = u;
  o.uv[1] = t;
  for (int k = 0; k < 3; ++k) o.colour[k] = colour[k];
  return o;
}

inline bool Finite(const OutVertex& o) {
  for (float f : o.position)
    if (!std::isfinite(f)) return false;
  return std::isfinite(o.uv[0]) && std::isfinite(o.uv[1]);
}

inline void Triangle(std::vector<OutVertex>& out, const OutVertex& a, const OutVertex& b, const OutVertex& c) {
  if (!Finite(a) || !Finite(b) || !Finite(c)) return;
  out.push_back(a);
  out.push_back(b);
  out.push_back(c);
}

inline bool Shows(const Vec3& colour) {
  bool any = false;
  for (float c : colour) {
    if (!std::isfinite(c)) return false;
    any |= c > 0;
  }
  return any;
}

}  // namespace detail

// Appends the parts to `out`.
inline void Build(const Asset& asset, const Parts& parts, const View& v, Geometry& out) {
  std::vector<std::array<double, 3>> world;
  for (const MeshDraw& m : parts.meshes) {
    if (m.shape >= asset.shapes.size() || m.picture >= asset.pictures.size() || !detail::Shows(m.colour)) continue;
    const Shape& shape = asset.shapes[m.shape];
    if (shape.uvs.size() != shape.positions.size()) continue;
    world.resize(shape.positions.size());
    for (size_t i = 0; i < world.size(); ++i) detail::World(v, Place(m.pose, shape.positions[i]), world[i].data());
    // A pose that mirrors the shape turns its faces inside out.
    const bool mirrored = m.pose.scale[0] * m.pose.scale[1] * m.pose.scale[2] < 0;
    std::vector<OutVertex>& list = out.Of(m.picture, true);
    for (size_t i = 0; i + 2 < shape.indices.size(); i += 3) {
      const uint32_t a = shape.indices[i], b = shape.indices[i + 1], c = shape.indices[i + 2];
      if (a >= world.size() || b >= world.size() || c >= world.size()) continue;
      if (!m.both_sides) {
        double e1[3], e2[3], toward = 0;
        for (int k = 0; k < 3; ++k) {
          e1[k] = world[b][k] - world[a][k];
          e2[k] = world[c][k] - world[a][k];
        }
        const double normal[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
        for (int k = 0; k < 3; ++k) toward += normal[k] * (v.eye[k] - world[a][k]);
        if (!((mirrored ? -toward : toward) > 0)) continue;
      }
      const auto corner = [&](uint32_t n) {
        return detail::Project(v, world[n].data(), shape.uvs[n][0] + m.uv_offset[0], shape.uvs[n][1] + m.uv_offset[1],
                               m.colour);
      };
      detail::Triangle(list, corner(a), corner(b), corner(c));
    }
  }
  for (const SpriteDraw& s : parts.sprites) {
    if (s.picture >= asset.pictures.size() || !(s.half_width > 0) || !(s.half_height > 0) || !detail::Shows(s.colour))
      continue;
    double at[3];
    detail::World(v, s.centre, at);
    static constexpr int kX[4] = {-1, 1, 1, -1}, kY[4] = {1, 1, -1, -1};
    OutVertex q[4];
    for (int i = 0; i < 4; ++i) {
      double w[3];
      for (int k = 0; k < 3; ++k) w[k] = at[k] + v.right[k] * s.half_width * kX[i] + v.up[k] * s.half_height * kY[i];
      q[i] = detail::Project(v, w, kX[i] < 0 ? 0.0f : 1.0f, kY[i] > 0 ? 0.0f : 1.0f, s.colour);
    }
    std::vector<OutVertex>& list = out.Of(s.picture, false);
    detail::Triangle(list, q[0], q[1], q[2]);
    detail::Triangle(list, q[0], q[2], q[3]);
  }
}

// ── the hand-off ─────────────────────────────────────────────────────

// The game thread publishes the player's car after every update; the renderer takes what is fresh. The renderer says
// back that it draws, so that something the car goes without is only taken away while this replaces it.
class Feed {
 public:
  struct Car {
    std::shared_ptr<const Asset> asset;
    Parts parts;
  };
  // A publication, or a say-so from the renderer, counts for this long (wall seconds).
  static constexpr double kFresh = 0.5;

  static double Now() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }

  void Publish(std::shared_ptr<const Asset> asset, Parts parts, double now = Now()) {
    std::lock_guard<std::mutex> guard(lock_);
    car_ = {std::move(asset), std::move(parts)};
    published_ = now;
  }
  // False when nothing is published or the publication is old.
  bool Take(Car* out, double now = Now()) const {
    std::lock_guard<std::mutex> guard(lock_);
    if (!car_.asset || now - published_ > kFresh) return false;
    *out = car_;
    return true;
  }
  void RendererDraws(double now = Now()) {
    std::lock_guard<std::mutex> guard(lock_);
    drawn_ = now;
  }
  bool RendererDrawing(double now = Now()) const {
    std::lock_guard<std::mutex> guard(lock_);
    return drawn_ >= 0 && now - drawn_ <= kFresh;
  }

 private:
  mutable std::mutex lock_;
  Car car_;
  double published_ = 0;
  double drawn_ = -1;
};

inline Feed& Global() {
  // Never destroyed: the game and render threads reach it until the process is gone.
  static Feed& feed = *new Feed();
  return feed;
}

}  // namespace larecomp::gpu::vehicle_fx
