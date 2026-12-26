// The paused car's motion blur: see paused_blur.h.

#include "paused_blur.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <map>

namespace mcla::gpu::paused_blur {

namespace {

constexpr uint32_t kFirstRegister = 69;

// Where the motion takes a point (row vectors).
void Apply(const temporal::Mat4& m, const double p[3], double out[3]) {
  for (int c = 0; c < 3; ++c) {
    out[c] = p[0] * m.m[0][c] + p[1] * m.m[1][c] + p[2] * m.m[2][c] + m.m[3][c];
  }
}

double Distance(const double a[3], const double b[3]) {
  return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
}

// The view (world to camera, row vectors) inside a view-projection given by its x, y and w columns. The projection's own
// scales are divided out. False when the columns do not hold three axes.
bool ViewOf(const double x[4], const double y[4], const double w[4], temporal::Mat4* view) {
  const double sx = std::hypot(x[0], x[1], x[2]);
  const double sy = std::hypot(y[0], y[1], y[2]);
  if (!(sx > 1e-6) || !(sy > 1e-6)) {
    return false;
  }
  *view = temporal::Identity();
  for (int r = 0; r < 4; ++r) {
    view->m[r][0] = x[r] / sx;
    view->m[r][1] = y[r] / sy;
    view->m[r][2] = -w[r];  // w is the distance ahead: the camera looks along minus its third axis
  }
  for (int a = 0; a < 3; ++a) {
    for (int b = a; b < 3; ++b) {
      double dot = 0.0;
      for (int r = 0; r < 3; ++r) {
        dot += view->m[r][a] * view->m[r][b];
      }
      if (!(std::fabs(dot - (a == b ? 1.0 : 0.0)) <= 0.01)) {
        return false;
      }
    }
  }
  return true;
}

// A side of the table's cubes: several times the reach, so a look-up mostly stays in one cube and is at most in two along each
// axis.
constexpr double kCell = 4.0 * kHeldMetres;

// The clamp passes a value that is not a number through, and that has no whole number to become.
int64_t CellOf(double value) {
  return std::isnan(value) ? 0 : int64_t(std::floor(std::clamp(value, -1e9, 1e9) / kCell));
}

}  // namespace

uint32_t PlaceTable::BucketOf(int64_t x, int64_t y, int64_t z) {
  const uint64_t mixed = uint64_t(x) * 73856093u ^ uint64_t(y) * 19349663u ^ uint64_t(z) * 83492791u;
  return uint32_t(mixed ^ (mixed >> 13)) & (kBuckets - 1);
}

void PlaceTable::Clear() {
  entries_.clear();
  first_.assign(kBuckets, -1);
}

void PlaceTable::Add(const At& at, uint32_t bits) {
  if (first_.empty()) {
    Clear();
  }
  int32_t& first = first_[BucketOf(CellOf(at[0]), CellOf(at[1]), CellOf(at[2]))];
  entries_.push_back({at, bits, first});
  first = int32_t(entries_.size()) - 1;
}

uint32_t PlaceTable::Near(const At& at) const {
  uint32_t bits = 0;
  if (entries_.empty()) {
    return bits;
  }
  for (int64_t x = CellOf(at[0] - kHeldMetres); x <= CellOf(at[0] + kHeldMetres); ++x) {
    for (int64_t y = CellOf(at[1] - kHeldMetres); y <= CellOf(at[1] + kHeldMetres); ++y) {
      for (int64_t z = CellOf(at[2] - kHeldMetres); z <= CellOf(at[2] + kHeldMetres); ++z) {
        // A bucket holds other cubes' places too: the distance decides.
        for (int32_t i = first_[BucketOf(x, y, z)]; i >= 0; i = entries_[size_t(i)].next) {
          const Entry& entry = entries_[size_t(i)];
          const double dx = at[0] - entry.at[0];
          const double dy = at[1] - entry.at[1];
          const double dz = at[2] - entry.at[2];
          if (dx * dx + dy * dy + dz * dz <= kHeldMetres * kHeldMetres) {
            bits |= entry.bits;
          }
        }
      }
    }
  }
  return bits;
}

bool CameraMotion(const float* host_bank, double step, temporal::Mat4* out) {
  const double hw = 0.5 * double(host_bank[62 * 4 + 0]);
  const double hh = 0.5 * double(host_bank[62 * 4 + 1]);
  if (!(hw >= 8.0 && hh >= 8.0)) {
    return false;
  }
  double now[3][4];
  double before[3][4];
  for (int r = 0; r < 4; ++r) {
    const float* a = host_bank + (8 + r) * 4;
    const float* b = host_bank + (kFirstRegister + r) * 4;
    now[0][r] = a[0];
    now[1][r] = a[1];
    now[2][r] = a[3];
    // c69 is the view-projection times the pixel matrix: x = hw (x + w), y = hh (w - y).
    before[0][r] = double(b[0]) / hw - double(b[3]);
    before[1][r] = double(b[3]) - double(b[1]) / hh;
    before[2][r] = b[3];
  }
  temporal::Mat4 view_now;
  temporal::Mat4 view_before;
  temporal::Mat4 place_now;
  temporal::Mat4 place_before;
  if (!ViewOf(now[0], now[1], now[2], &view_now) || !ViewOf(before[0], before[1], before[2], &view_before) ||
      !temporal::Inverse(view_now, &place_now) || !temporal::Inverse(view_before, &place_before)) {
    return false;
  }
  const temporal::Mat4 moved = temporal::Mul(view_before, place_now);
  const double cosine = 0.5 * (moved.m[0][0] + moved.m[1][1] + moved.m[2][2] - 1.0);
  if (!temporal::Finite(moved) || !(Distance(place_now.m[3], place_before.m[3]) <= kTopSpeed * step) ||
      !(cosine >= kCutCosine)) {
    return false;
  }
  *out = moved;
  return true;
}

void PausedBlur::NoteDraw(uint32_t ids, const double at[3]) {
  if (done_) {
    for (auto& part : places_) {
      for (auto& axis : part) {
        axis.clear();
      }
    }
    ids_ = 0;
    done_ = false;
  }
  if (!std::isfinite(at[0]) || !std::isfinite(at[1]) || !std::isfinite(at[2])) {
    return;
  }
  // An empty world matrix says nothing about where the draw stands.
  if (at[0] == 0.0 && at[1] == 0.0 && at[2] == 0.0) {
    return;
  }
  for (uint32_t k = 1; k < kIds; ++k) {
    if (!(ids & (1u << k)) || places_[k][0].size() >= kMaxDraws) {
      continue;
    }
    for (int c = 0; c < 3; ++c) {
      places_[k][c].push_back(at[c]);
    }
    ids_ |= 1u << k;
  }
}

bool PausedBlur::Centre(const Places& places, uint32_t ids, uint32_t k, double out[3]) {
  if (!(ids & (1u << k))) {
    return false;
  }
  for (int c = 0; c < 3; ++c) {
    // A copy: the three lists belong together, one place a draw.
    std::vector<double>& values = scratch_;
    values.assign(places[k][c].begin(), places[k][c].end());
    const auto middle = values.begin() + std::ptrdiff_t(values.size() / 2);
    std::nth_element(values.begin(), middle, values.end());
    out[c] = *middle;
  }
  ++middles_;
  return true;
}

void PausedBlur::Play(uint32_t valid, const temporal::Mat4* motion, const temporal::Mat4* camera, double step) {
  if (!(step > 0.0)) {
    return;
  }
  // The buffers change hands, nothing is copied or computed but the matrices. This frame's draws are used up.
  const auto swap = [](Places& a, Places& b) {
    for (uint32_t k = 0; k < kIds; ++k) {
      for (int c = 0; c < 3; ++c) {
        a[k][c].swap(b[k][c]);
      }
    }
  };
  swap(older_.places, newest_.places);
  older_.held = newest_.held;
  older_.ids = newest_.ids;
  older_.valid = newest_.valid;
  older_.step = newest_.step;
  older_.camera_held = newest_.camera_held;
  older_.camera = newest_.camera;
  std::copy(newest_.motion, newest_.motion + kIds, older_.motion);
  swap(newest_.places, places_);
  newest_.held = true;
  newest_.ids = ids_;
  newest_.valid = valid;
  newest_.step = step;
  newest_.camera_held = camera != nullptr;
  if (camera) {
    newest_.camera = *camera;
  }
  std::copy(motion, motion + kIds, newest_.motion);
  done_ = true;
}

void PausedBlur::Forget() {
  older_.held = false;
  newest_.held = false;
  parts_.clear();
  signatures_stale_ = true;
}

void PausedBlur::Settle() {
  // The newest frame's motion is never used: the last one before a menu holds the paused matrices. The frame before it
  // has a frame of play after it. With no such frame (one frame of play between two menus) the parts of the last pause
  // stand.
  if (older_.held) {
    parts_.clear();
    signatures_stale_ = true;
    for (uint32_t k = 1; k < kIds; ++k) {
      Part part;
      if (!older_.camera_held || !(older_.valid & (1u << k)) || !Centre(older_.places, older_.ids, k, part.at)) {
        continue;
      }
      part.motion = older_.motion[k];
      part.seen = temporal::Mul(older_.motion[k], older_.camera);
      part.step = older_.step;
      std::copy(part.at, part.at + 3, part.from);
      double before[3];
      Apply(part.motion, part.from, before);
      if (Distance(part.from, before) <= kTopSpeed * part.step) {
        parts_.push_back(part);
      }
    }
  }
  if (newest_.held && !parts_.empty()) {
    // Follow the parts to where they stand in the newest frame.
    double at[kIds][3];
    uint32_t found_ids = 0;
    for (uint32_t k = 1; k < kIds; ++k) {
      if (Centre(newest_.places, newest_.ids, k, at[k])) {
        found_ids |= 1u << k;
      }
    }
    for (Part& part : parts_) {
      double before[3];
      Apply(part.motion, part.from, before);
      double expected[3];
      for (int c = 0; c < 3; ++c) {
        expected[c] = part.at[c] + (part.from[c] - before[c]) * (newest_.step / part.step);
      }
      double best = kMatchMetres;
      double found[3];
      std::copy(expected, expected + 3, found);
      for (uint32_t k = 1; k < kIds; ++k) {
        if (!(found_ids & (1u << k))) {
          continue;
        }
        const double d = std::min(Distance(at[k], expected), Distance(at[k], part.at));
        if (d < best) {
          best = d;
          std::copy(at[k], at[k] + 3, found);
        }
      }
      std::copy(found, found + 3, part.at);
      part.held = false;  // play went on: the next pause finds it again
      signatures_stale_ = true;
    }
  }
  older_.held = false;
  newest_.held = false;
}

void PausedBlur::FindByMiddles(Found (&found)[kIds]) {
  struct Pair {
    double distance;
    uint32_t id;
    size_t part;
  };
  std::vector<Pair> pairs;
  double at[kIds][3] = {};
  for (uint32_t k = 1; k < kIds; ++k) {
    if (!Centre(places_, ids_, k, at[k])) {
      continue;
    }
    for (size_t i = 0; i < parts_.size(); ++i) {
      const double d = Distance(at[k], parts_[i].at);
      if (d < kMatchMetres) {
        pairs.push_back({d, k, i});
      }
    }
  }
  std::sort(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b) { return a.distance < b.distance; });
  std::vector<uint8_t> taken(parts_.size(), 0);
  for (const Pair& pair : pairs) {
    if (found[pair.id].part || taken[pair.part]) {
      continue;
    }
    taken[pair.part] = 1;
    found[pair.id].part = &parts_[pair.part];
    std::copy(at[pair.id], at[pair.id] + 3, found[pair.id].at);
  }
}

void PausedBlur::FindByPlaces(Found (&found)[kIds]) {
  // The places of each ID's draws in this frame, each once.
  std::vector<At> places[kIds];
  for (uint32_t k = 1; k < kIds; ++k) {
    if (!(ids_ & (1u << k))) {
      continue;
    }
    seen_.Clear();
    At last = {};
    for (size_t i = 0; i < places_[k][0].size(); ++i) {
      const At at = {places_[k][0][i], places_[k][1][i], places_[k][2][i]};
      if (i && at == last) {
        continue;  // one piece drawn again, the usual case
      }
      last = at;
      if (!seen_.Near(at)) {
        seen_.Add(at, 1);
        places[k].push_back(at);
      }
    }
  }
  struct Pair {
    double key;  // the smaller, the better
    uint32_t id;
    size_t part;
  };
  std::vector<uint8_t> taken(parts_.size(), 0);
  std::vector<Pair> pairs;
  const auto by_key = [](const Pair& a, const Pair& b) { return a.key < b.key; };
  const auto assign = [&]() {
    std::stable_sort(pairs.begin(), pairs.end(), by_key);
    for (const Pair& pair : pairs) {
      Part& part = parts_[pair.part];
      if (found[pair.id].part || taken[pair.part]) {
        continue;
      }
      taken[pair.part] = 1;
      found[pair.id].part = &part;
    }
    pairs.clear();
  };
  // A part this pause has seen: the ID that draws the most of the same places, as a share of both sets.
  static_assert(kIds <= 32, "a bit a part");
  if (signatures_stale_) {
    signatures_stale_ = false;
    signatures_.Clear();
    for (size_t i = 0; i < parts_.size(); ++i) {
      if (parts_[i].held) {
        for (const At& at : parts_[i].draws) {
          signatures_.Add(at, 1u << i);
        }
      }
    }
  }
  uint32_t shared[kIds][kIds] = {};  // [part][id]
  for (uint32_t k = 1; k < kIds; ++k) {
    for (const At& at : places[k]) {
      for (uint32_t bits = signatures_.Near(at); bits; bits &= bits - 1) {
        ++shared[std::countr_zero(bits)][k];
      }
    }
  }
  for (size_t i = 0; i < parts_.size(); ++i) {
    for (uint32_t k = 1; k < kIds; ++k) {
      if (const uint32_t both = shared[i][k]) {
        pairs.push_back({-double(both) / double(places[k].size() + parts_[i].draws.size() - both), k, i});
      }
    }
  }
  assign();
  // The others, by their middles: a part the pause has not seen yet, or one that now shares no place with itself (another
  // level of detail).
  double middle[kIds][3] = {};
  for (uint32_t k = 1; k < kIds; ++k) {
    double* at = middle[k];
    if (found[k].part || !Centre(places_, ids_, k, at)) {
      continue;
    }
    for (size_t i = 0; i < parts_.size(); ++i) {
      const double d = Distance(at, parts_[i].held ? parts_[i].paused : parts_[i].at);
      if (!taken[i] && d < (parts_[i].held ? kRefindMetres : kMatchMetres)) {
        pairs.push_back({d, k, i});
      }
    }
  }
  assign();
  for (uint32_t k = 1; k < kIds; ++k) {
    if (!found[k].part) {
      continue;
    }
    Part& part = parts_[size_t(found[k].part - parts_.data())];
    if (!part.held) {
      part.held = true;
      std::copy(middle[k], middle[k] + 3, part.paused);  // never held: found by this middle
      part.draws = places[k];
      signatures_stale_ = true;
    }
    std::copy(part.paused, part.paused + 3, found[k].at);
  }
}

uint32_t PausedBlur::Paused(float* host_bank, bool held) {
  if (older_.held || newest_.held) {
    Settle();
  }
  if (parts_.empty()) {
    return 0;
  }
  Found found[kIds];
  if (held) {
    FindByPlaces(found);
  } else {
    FindByMiddles(found);
  }
  uint32_t written = 0;
  for (uint32_t k = 1; k < kIds; ++k) {
    if (!found[k].part) {
      continue;
    }
    const Part& part = *found[k].part;
    const double* at = found[k].at;
    const double stretch = std::min(kShutterSeconds / part.step, kMaxStretch);
    // The motion about the place it was read at, moved to where the part stands now, its displacements stretched.
    temporal::Mat4 there = temporal::Identity();
    temporal::Mat4 back = temporal::Identity();
    for (int c = 0; c < 3; ++c) {
      there.m[3][c] = part.from[c] - at[c];
      back.m[3][c] = at[c] - part.from[c];
    }
    const temporal::Mat4 moved = temporal::Mul(temporal::Mul(there, part.seen), back);
    temporal::Mat4 scaled = temporal::Identity();
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) {
        scaled.m[r][c] += stretch * (moved.m[r][c] - scaled.m[r][c]);
      }
    }
    float* slot = host_bank + (kFirstRegister + 4 * k) * 4;
    temporal::Mat4 neutral;
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) {
        neutral.m[r][c] = double(slot[r * 4 + c]);
      }
    }
    const temporal::Mat4 out = temporal::Mul(scaled, neutral);
    if (!temporal::Finite(out)) {
      continue;
    }
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) {
        slot[r * 4 + c] = float(out.m[r][c]);
      }
    }
    ++written;
  }
  return written;
}

std::string PausedBlur::Describe() const {
  std::string out;
  char text[96];
  for (uint32_t k = 1; k < kIds; ++k) {
    if (!(ids_ & (1u << k))) {
      continue;
    }
    std::map<std::array<long, 3>, int> counts;
    for (size_t i = 0; i < places_[k][0].size(); ++i) {
      ++counts[{std::lround(places_[k][0][i] * 100), std::lround(places_[k][1][i] * 100), std::lround(places_[k][2][i] * 100)}];
    }
    out += " |" + std::to_string(k) + ":";
    for (const auto& [at, count] : counts) {
      std::snprintf(text, sizeof(text), " (%.2f,%.2f,%.2f)x%d", at[0] * 0.01, at[1] * 0.01, at[2] * 0.01, count);
      out += text;
    }
  }
  out += " || kept:";
  for (const Part& part : parts_) {
    std::snprintf(text, sizeof(text), " (%.2f,%.2f,%.2f)", part.at[0], part.at[1], part.at[2]);
    out += text;
  }
  return out;
}

}  // namespace mcla::gpu::paused_blur
