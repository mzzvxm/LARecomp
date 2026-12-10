#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <format>
#include <numbers>
#include <string>
#include <string_view>
#include <vector>

#include "gi_apply_rules.h"
#include "rt_as_rules.h"
#include "rt_world_frame_rules.h"

namespace mcla::gpu::denoiser_reference {

inline constexpr float kCameraMetres = .0005f;
inline constexpr float kCameraDegrees = .002f;
inline constexpr float kActorMetres = .001f;
inline constexpr float kActorDegrees = .02f;

// A combined draw isolates the bounce only when no other light is added.
inline bool CanCaptureComposite(bool gi, bool beams, bool direct) { return gi && !beams && !direct; }

// A guest colour surface can be padded to 32 pixels before it is scaled.
// Its unpadded extent must map to the bounce grid at the same pixel scale.
inline bool ApplyTargetMatches(uint32_t grid_width, uint32_t grid_height,
                               uint32_t colour_width, uint32_t colour_height, uint32_t scale_twentieths) {
  if (!scale_twentieths) return false;
  const auto matches = [scale_twentieths](uint32_t grid, uint32_t colour) {
    if (!grid) return false;
    const uint64_t guest = (uint64_t(grid) * 20 + scale_twentieths / 2) / scale_twentieths;
    return (guest * scale_twentieths + 10) / 20 == grid &&
           (colour == guest || colour == (guest + 31) / 32 * 32);
  };
  return matches(grid_width, colour_width) && matches(grid_height, colour_height);
}

inline float Distance(const float* a, const float* b) {
  return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
}

inline float Degrees(const float* a, const float* b) {
  const float x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
  return std::atan2(std::hypot(x, y, z), rt_hit::Dot3(a, b)) * (180.f / std::numbers::pi_v<float>);
}

using WorldRows = std::array<uint32_t, rt_world::kTotalRows * 4>;

inline bool ReadsLamps(const WorldRows& rows) {
  return (rows[4 * rt_world::kRowStatus + 1] & rt_world::kWorldLamps) &&
         std::bit_cast<float>(rows[4 * rt_world::kRowStatus + 3]) > 0.f;
}

inline WorldRows TraceLighting(WorldRows rows) {
  using namespace rt_world;
  // Keep this projection aligned with GiPixelTrace's CityHitShadeHit calls in
  // gi_pixel_trace_cs.hlsl. The GI path in city_hit_shade.hlsli consumes the
  // sun, lamp and static-emitter fields loaded by rt_world_frame.hlsli.
  // Retain the renderer's hour and weather as identity evidence. The trace
  // also reads the grid and cell ranges when it evaluates street lamps.
  const bool lamps = ReadsLamps(rows);
  rows[kRowStatus * 4] = 0;
  rows[kRowStatus * 4 + 1] &= kWorldValid | (lamps ? kWorldLamps : 0u);
  // The bounce integral uses scene-linear radiance. Exposure is checked
  // separately against the source and weather remains identity evidence.
  rows[kRowLight * 4] = rows[kRowLight * 4 + 3] = 0;
  rows[kRowCamera * 4 + 3] = 0;
  std::fill_n(rows.begin() + 4 * kRowSunWorld, 4, 0u);
  if (!lamps) std::fill_n(rows.begin() + 4 * kRowGrid, 12, 0u);
  rows[kRowCounts * 4 + 1] = rows[kRowCounts * 4 + 3] = 0;
  std::fill_n(rows.begin() + 4 * kRowCalibration, 4, 0u);
  // The bounce permutation does not opt into the class calibration gains.
  std::fill_n(rows.begin() + 4 * kRowGains, kClasses, 0u);
  rows[kRowEmitters * 4] = rows[kRowEmitters * 4 + 2];  // only the static prefix is read
  if (!rows[kRowEmitters * 4]) rows[kRowEmitters * 4 + 1] = 0;
  rows[kRowEmitters * 4 + 3] = 0;
  std::fill_n(rows.begin() + 4 * (kRowEmitters + 1), 8, 0u);
  rows[kRowSchedule * 4 + 2] = rows[kRowSchedule * 4 + 3] = 0;
  rows[3] &= rt_hit::kFrameShade | rt_hit::kFrameSun | rt_hit::kFramePbr;
  rows[7] = 0;  // CityHitSunVisible uses the bake's fixed shadow ray reach.
  // The GI hit path uses sun and ambient light. The environment slots,
  // reflection gains and sky colour are for other hit shading modes.
  std::fill_n(rows.begin() + 3 * 4, 2 * 4, 0u);
  for (size_t row = 5; row <= 7; ++row) rows[row * 4 + 3] = 0;
  std::fill(rows.begin() + 8 * 4, rows.begin() + 4 * kRowStatus, 0u);
  return rows;
}

struct CityReadiness {
  uint64_t frame = 0, instances = 0, sectors = 0, textures = 0, texture_pending_bytes = 0;
  uint32_t loading = 0, stable = 0;

  void Observe(uint64_t present, uint32_t pending, uint64_t count, uint64_t table, uint64_t textures_version,
               uint64_t pending_texture_bytes = 0) {
    if (present == frame) return;
    const bool consecutive = frame && present == frame + 1 && !loading && !texture_pending_bytes &&
                             instances == count && sectors == table && textures == textures_version;
    stable = !pending && !pending_texture_bytes && count && table ? (consecutive ? stable + 1 : 1) : 0;
    frame = present;
    loading = pending;
    instances = count;
    sectors = table;
    textures = textures_version;
    texture_pending_bytes = pending_texture_bytes;
  }
};

struct SourceSelection {
  enum class Action { kIgnore, kGap, kSelect };
  uint64_t seen = 0, last_update = 0;
  bool selected = false;

  bool WantsCandidate(uint32_t offset) const { return seen == offset && !selected; }

  Action Present(bool capture, uint64_t update, uint32_t offset) {
    if (!capture || selected) return Action::kIgnore;
    if (seen && update != last_update + 1) return Action::kGap;
    last_update = update;
    selected = seen++ == offset;
    return selected ? Action::kSelect : Action::kIgnore;
  }
};

template <class Seeds>
std::string_view StageProblem(const Seeds& seeds, uint32_t rays, uint32_t complete, const Seeds& prior) {
  if (rays != (complete ? 2 * complete : 512) || rays > 4096) {
    return "the reference stages must increase from 512 to at most 4096 rays per group";
  }
  auto unique = seeds;
  std::ranges::sort(unique);
  if (std::ranges::adjacent_find(unique) != unique.end() || !unique.front() || (complete && seeds != prior)) {
    return "batch streams repeat or changed between stages";
  }
  return {};
}

struct PoseComparison {
  std::string error;
  bool residency_changed = false;
  bool actor_transform_changed = false;
  float camera_metres = 0.f, camera_degrees = 0.f, actor_metres = 0.f, actor_degrees = 0.f;

  void Add(std::string message) {
    if (!error.empty()) error += " | ";
    error += message;
  }
};

struct PoseSnapshot {
  gi_apply::Frame camera{};
  std::array<uint32_t, 9> layout{};
  std::array<float, 2> jitter{};
  float exposure = 0.f;
  WorldRows lighting{};
  std::vector<uint32_t> lamps;
  std::vector<rt_as::InstanceKey> tlas;
  uint64_t hit_epoch = 0, sectors_version = 0, textures_version = 0;
  std::string error;

  // The view-space rows were made by dotting their world vector with the
  // view basis. Undo that rotation before comparing the lamp's physical pose.
  std::array<double, 3> WorldLampVector(size_t word, bool position) const {
    std::array<double, 3> result{};
    for (size_t axis = 0; axis < 3; ++axis) {
      if (position) result[axis] = camera.position[axis];
      for (size_t channel = 0; channel < 3; ++channel) {
        result[axis] += double(std::bit_cast<float>(lighting[4 * (5 + axis) + channel])) *
                        std::bit_cast<float>(lamps[word + channel]);
      }
    }
    return result;
  }

  void CompareLamps(const PoseSnapshot& other, bool held, PoseComparison& result) const {
    using namespace rt_world;
    const uint32_t a_count = ReadsLamps(lighting) ? lighting[4 * kRowCounts] : 0;
    const uint32_t b_count = ReadsLamps(other.lighting) ? other.lighting[4 * kRowCounts] : 0;
    const size_t first = 4 * (1 + CellRowsFor(lighting[4 * kRowCounts + 2]));
    const uint32_t a_emitters = lighting[4 * kRowEmitters + 2];
    const uint32_t b_emitters = other.lighting[4 * kRowEmitters + 2];
    const size_t emit = 4 * lighting[4 * kRowEmitters + 1];
    const size_t other_emit = 4 * other.lighting[4 * kRowEmitters + 1];
    const auto different = [&](size_t a, size_t b) {
      result.Add(std::format("bounce lamp row {}, channel {} changed (0x{:08x} vs 0x{:08x})",
                             a / 4, a % 4, lamps[a], other.lamps[b]));
    };
    if (a_count != b_count || (a_count && (first != 4 * (1 + CellRowsFor(other.lighting[4 * kRowCounts + 2])) ||
          first + a_count * 12 > std::min(lamps.size(), other.lamps.size())))) {
      result.Add("bounce lamp table layout changed");
    } else if (a_count) {
      for (size_t i = 4; i < first + a_count * 12; ++i) {
        const size_t row = (i >= first) ? (i - first) / 4 % 3 : 2;
        if (lamps[i] == other.lamps[i]) continue;
        if (!held && row < 2 && i % 4 < 3) {
          const size_t word = i - i % 4;
          const auto a = WorldLampVector(word, row == 0);
          const auto b = other.WorldLampVector(word, row == 0);
          const double distance = std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
          if (distance <= (row == 0 ? kCameraMetres : .000035)) continue;
        }
        different(i, i);
        break;
      }
    }
    if (a_emitters != b_emitters || emit + a_emitters * 16 > lamps.size() ||
        other_emit + b_emitters * 16 > other.lamps.size()) {
      result.Add("bounce static emitter table layout changed");
    } else {
      for (size_t i = 0; i < a_emitters * 16; ++i) {
        if (lamps[emit + i] == other.lamps[other_emit + i]) continue;
        different(emit + i, other_emit + i);
        break;
      }
    }
  }

  PoseComparison Compare(const PoseSnapshot& other, bool held) const {
    PoseComparison result;
    if (!other.error.empty()) result.Add(other.error);
    if (layout != other.layout) result.Add("the render, sampling grid or bounce layout changed");
    if (jitter != other.jitter) result.Add("the actual render jitter changed");
    const auto& a = camera;
    const auto& b = other.camera;
    result.camera_metres = Distance(a.position, b.position);
    result.camera_degrees = std::max({Degrees(a.right, b.right), Degrees(a.up, b.up), Degrees(a.forward, b.forward)});
    if (!(result.camera_metres <= (held ? 0.f : kCameraMetres) &&
          result.camera_degrees <= (held ? 0.f : kCameraDegrees)) || a.tan_x != b.tan_x || a.tan_y != b.tan_y ||
        !std::equal(std::begin(a.lin), std::end(a.lin), b.lin)) {
      result.Add(std::format("ray camera or lens changed ({:.7f} m, {:.7f} degrees)", result.camera_metres, result.camera_degrees));
    }
    if (tlas.size() != other.tlas.size() || hit_epoch != other.hit_epoch) {
      result.residency_changed = true;
      result.Add(std::format("ray-scene support changed ({} vs {} instances, hit epochs {} vs {})",
                             tlas.size(), other.tlas.size(), hit_epoch, other.hit_epoch));
    }
    if (sectors_version != other.sectors_version) {
      result.residency_changed = true;
      result.Add(std::format("city hit-sector table changed ({} vs {})", sectors_version, other.sectors_version));
    }
    if (textures_version != other.textures_version) {
      result.residency_changed = true;
      result.Add(std::format("city texture residency changed ({} vs {})", textures_version, other.textures_version));
    }
    bool identity_changed = false, city_changed = false, actor_changed = false;
    for (size_t i = 0; i < std::min(tlas.size(), other.tlas.size()); ++i) {
      auto first = tlas[i];
      auto second = other.tlas[i];
      const auto x = std::bit_cast<std::array<float, 12>>(first.transform);
      const auto y = std::bit_cast<std::array<float, 12>>(second.transform);
      first.transform = second.transform = {};
      if (first != second) {
        if (!identity_changed) result.Add(std::format("ray-scene instance {} changed mesh identity or visibility", i));
        identity_changed = true;
        continue;
      }
      if (tlas[i].transform == other.tlas[i].transform) continue;
      const bool city = (first.mask & 0x80u) != 0;
      const float shift = std::hypot(x[3] - y[3], x[7] - y[7], x[11] - y[11]);
      const float turn = std::max({Degrees(&x[0], &y[0]), Degrees(&x[4], &y[4]), Degrees(&x[8], &y[8])});
      float scale_delta = 0.f;
      for (size_t row = 0; row < 12; row += 4) {
        const float delta = std::abs(std::hypot(x[row], x[row + 1], x[row + 2]) -
                                     std::hypot(y[row], y[row + 1], y[row + 2]));
        scale_delta = std::max(scale_delta, delta);
      }
      if (held || !(shift <= (city ? .005f : kActorMetres) && turn <= kActorDegrees && scale_delta <= .0002f) ||
          !std::ranges::all_of(y, [](float word) { return std::isfinite(word); })) {
        bool& reported = city ? city_changed : actor_changed;
        if (!reported) result.Add(std::format("{} transform {} changed ({:.7f} m, {:.7f} degrees, scale {:.7f})",
                                              city ? "city instance" : "actor part", i, shift, turn, scale_delta));
        reported = true;
      }
      if (!city) {
        result.actor_metres = std::max(result.actor_metres, shift);
        result.actor_degrees = std::max(result.actor_degrees, turn);
      }
    }
    if (exposure != other.exposure) result.Add("bounce exposure changed");
    result.actor_transform_changed = actor_changed;
    for (size_t i = 0; i < lighting.size(); ++i) {
      if (lighting[i] == other.lighting[i]) continue;
      const size_t row = i / 4, channel = i % 4;
      const bool position = row == rt_world::kRowCamera && channel < 3;
      const bool direction = (row == 0 || (row >= 5 && row <= 7)) && channel < 3;
      const float x = std::bit_cast<float>(lighting[i]), y = std::bit_cast<float>(other.lighting[i]);
      if (!held && (position || direction) && std::abs(x - y) <= (position ? kCameraMetres : .000035f)) continue;
      result.Add(std::format("bounce lighting row {}, channel {} changed (0x{:08x} vs 0x{:08x})",
                             row, channel, lighting[i], other.lighting[i]));
      break;
    }
    CompareLamps(other, held, result);
    return result;
  }
};

}  // namespace mcla::gpu::denoiser_reference
