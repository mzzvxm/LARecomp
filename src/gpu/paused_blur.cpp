// The paused car's motion blur: see paused_blur.h.

#include "paused_blur.h"

#include <algorithm>
#include <cmath>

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

}  // namespace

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

bool PausedBlur::Centre(uint32_t k, double out[3]) const {
  if (!(ids_ & (1u << k))) {
    return false;
  }
  for (int c = 0; c < 3; ++c) {
    std::vector<double> values = places_[k][c];
    const auto middle = values.begin() + std::ptrdiff_t(values.size() / 2);
    std::nth_element(values.begin(), middle, values.end());
    out[c] = *middle;
  }
  return true;
}

void PausedBlur::Play(uint32_t valid, const temporal::Mat4* motion, double step) {
  if (!(step > 0.0)) {
    return;
  }
  // The frame before this one now has a frame of play after it, so its motion is one to keep: follow its parts to where
  // they stand in this frame.
  parts_ = std::move(newest_);
  for (Part& part : parts_) {
    double before[3];
    Apply(part.motion, part.from, before);
    double expected[3];
    for (int c = 0; c < 3; ++c) {
      expected[c] = part.at[c] + (part.from[c] - before[c]) * (step / part.step);
    }
    double best = kMatchMetres;
    double found[3];
    std::copy(expected, expected + 3, found);
    for (uint32_t k = 1; k < kIds; ++k) {
      double at[3];
      if (!Centre(k, at)) {
        continue;
      }
      const double d = std::min(Distance(at, expected), Distance(at, part.at));
      if (d < best) {
        best = d;
        std::copy(at, at + 3, found);
      }
    }
    std::copy(found, found + 3, part.at);
  }
  newest_.clear();
  for (uint32_t k = 1; k < kIds; ++k) {
    Part part;
    if (!(valid & (1u << k)) || !Centre(k, part.at)) {
      continue;
    }
    part.motion = motion[k];
    part.step = step;
    std::copy(part.at, part.at + 3, part.from);
    newest_.push_back(part);
  }
}

uint32_t PausedBlur::Paused(float* host_bank) const {
  struct Pair {
    double distance;
    uint32_t id;
    size_t part;
  };
  std::vector<Pair> pairs;
  double at[kIds][3] = {};
  for (uint32_t k = 1; k < kIds; ++k) {
    if (!Centre(k, at[k])) {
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
  uint32_t ids_taken = 0;
  std::vector<uint8_t> taken(parts_.size(), 0);
  uint32_t written = 0;
  for (const Pair& pair : pairs) {
    if ((ids_taken & (1u << pair.id)) || taken[pair.part]) {
      continue;
    }
    ids_taken |= 1u << pair.id;
    taken[pair.part] = 1;
    const Part& part = parts_[pair.part];
    const double stretch = std::min(kShutterSeconds / part.step, kMaxStretch);
    // The motion about the place it was read at, moved to where the part stands now, its displacements stretched.
    temporal::Mat4 there = temporal::Identity();
    temporal::Mat4 back = temporal::Identity();
    for (int c = 0; c < 3; ++c) {
      there.m[3][c] = part.from[c] - at[pair.id][c];
      back.m[3][c] = at[pair.id][c] - part.from[c];
    }
    const temporal::Mat4 moved = temporal::Mul(temporal::Mul(there, part.motion), back);
    temporal::Mat4 scaled = temporal::Identity();
    for (int r = 0; r < 4; ++r) {
      for (int c = 0; c < 4; ++c) {
        scaled.m[r][c] += stretch * (moved.m[r][c] - scaled.m[r][c]);
      }
    }
    float* slot = host_bank + (kFirstRegister + 4 * pair.id) * 4;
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

}  // namespace mcla::gpu::paused_blur
