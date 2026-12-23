#pragma once
// ===========================================================================
// MCLA GPU renderer -- which light constants are the world's (pure)
// ===========================================================================
// The occlusion, the contact shadows and everything that asks them for the sun take the frame's light (ambient, sun colour,
// sun direction) from the constants of the main view's colour draws: the value most of them carry. A CAR'S DRAWS DO NOT
// CARRY THE SUN: what their c16 holds reads as a light below the horizon (car_shadow_map.h). From a high camera the sky and
// most of the road's draws leave the picture, the cars' draws outnumber the world's, and the frame would take a car's
// value: the sun then reads as set and the sun shadows go. So a draw has no say while the frame has any draw of the world
// when it writes a vehicle's stencil ID (moving cars) or its c16 is not a unit vector (a direction is one; this also takes
// parked cars, which write no ID).
//
// In the garage the room and the car are lit together and the vote stays over all draws.
//
// The sun shafts and the volumetric light take their sun by the same rule, each from its own draws.
// ===========================================================================

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace mcla::gpu::ao_light {

inline constexpr size_t kSlots = 8;

// Stencil IDs above 1 are vehicles'.
inline bool VehicleId(uint32_t stencil_ids) { return (stencil_ids & ~1u) != 0; }
// A sun's direction has length 1.
inline bool IsDirection(const float c16[3]) {
  const float length = std::sqrt(c16[0] * c16[0] + c16[1] * c16[1] + c16[2] * c16[2]);
  return std::abs(length - 1.0f) <= 0.01f;  // false for a NaN
}
inline bool WorldsDraw(uint32_t stencil_ids, const float c16[3]) { return !VehicleId(stencil_ids) && IsDirection(c16); }

// The values of one set of draws and how many carry each. Raw: the constants, compared with ==.
template <class Raw>
struct Table {
  struct Seen {
    Raw raw{};
    uint32_t draws = 0;
  };
  std::array<Seen, kSlots> seen{};
  uint32_t count = 0;
  uint32_t overflow = 0;  // draws with a value past the table's room
  uint32_t draws = 0;

  void Note(const Raw& raw) {
    ++draws;
    for (uint32_t i = 0; i < count; ++i) {
      if (seen[i].raw == raw) {
        ++seen[i].draws;
        return;
      }
    }
    if (count < kSlots) {
      seen[count++] = {raw, 1};
    } else {
      ++overflow;
    }
  }

  // The value most draws carry; the later of two equals. Null: no draw.
  const Seen* Commonest() const {
    const Seen* best = nullptr;
    for (uint32_t i = 0; i < count; ++i) {
      if (!best || seen[i].draws >= best->draws) best = &seen[i];
    }
    return best;
  }
};

// One frame's votes: of every draw, and of the world's draws alone (a table of its own, so the cars' values take none of
// its room).
template <class Raw>
struct Votes {
  Table<Raw> all;
  Table<Raw> world;
  // For the census: [vehicle ID ? 2 : 0] + [c16 a direction ? 1 : 0].
  std::array<uint32_t, 4> kinds{};

  void Clear() { *this = Votes{}; }

  void Note(const Raw& raw, uint32_t stencil_ids, const float c16[3]) {
    all.Note(raw);
    ++kinds[(VehicleId(stencil_ids) ? 2u : 0u) + (IsDirection(c16) ? 1u : 0u)];
    if (WorldsDraw(stencil_ids, c16)) world.Note(raw);
  }
};

// The held light's scene: the kind of view and the hour's jumps.
inline uint64_t SceneOf(uint64_t hour_jumps, bool pause_view) { return (hour_jumps << 1) | (pause_view ? 1u : 0u); }

// The last world light, kept for the frames that have none. `scene` changes when the view's kind or the hour jumps.
template <class Raw>
struct Held {
  Raw raw{};
  uint64_t scene = 0;
  bool valid = false;

  void Keep(const Votes<Raw>& votes, uint64_t now_scene, bool garage) {
    const auto* world = garage ? nullptr : votes.world.Commonest();
    if (world) *this = {world->raw, now_scene, true};
  }
};

// The frame's light: in the garage the commonest of all draws; else the world's commonest; else the held world light of the
// same scene; else the commonest of all. False: the frame has no colour draw.
template <class Raw>
bool Pick(const Votes<Raw>& votes, const Held<Raw>& held, uint64_t scene, bool garage, Raw* out, uint32_t* draws_with_it) {
  const auto* all = votes.all.Commonest();
  if (!all) return false;
  if (const auto* world = garage ? nullptr : votes.world.Commonest()) {
    *out = world->raw;
    *draws_with_it = world->draws;
  } else if (!garage && held.valid && held.scene == scene) {
    *out = held.raw;
    *draws_with_it = 0;
  } else {
    *out = all->raw;
    *draws_with_it = all->draws;
  }
  return true;
}

}  // namespace mcla::gpu::ao_light
