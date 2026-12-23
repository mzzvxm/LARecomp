#pragma once
// ===========================================================================
// MCLA GPU renderer -- which light constants are the world's (pure)
// ===========================================================================
// The occlusion, the contact shadows and everything that asks them for the sun take the frame's light (ambient, sun colour,
// sun direction) from the constants of the main view's colour draws: the value most of them carry. A CAR'S DRAWS CARRY A
// LIGHT OF THEIR OWN, which can point below the horizon while the world's sun is high (car_shadow_map.h). From a high camera
// the sky and most of the road's draws leave the picture, the cars' draws outnumber the world's, and the frame would take a
// car's light: the sun then reads as set and the sun shadows go. So a vehicle's draw (one that writes a vehicle's stencil
// ID) has no say while the frame has any other draw.
//
// In the garage the room and the car are lit together and the vote stays over all draws.
// ===========================================================================

#include <array>
#include <cstddef>
#include <cstdint>

namespace mcla::gpu::ao_light {

inline constexpr size_t kSlots = 8;
// How long a world light stands in for a frame that has only vehicle draws.
inline constexpr uint64_t kHoldFrames = 120;

// One frame's votes. Raw: the constants, compared with ==.
template <class Raw>
struct Votes {
  struct Seen {
    Raw raw{};
    uint32_t draws = 0;
    uint32_t world = 0;  // of them, not a vehicle's
  };
  std::array<Seen, kSlots> seen{};
  uint32_t count = 0;
  uint32_t overflow = 0;  // draws with a value past the table's room
  uint32_t draws = 0;
  uint32_t world_draws = 0;

  void Clear() { *this = Votes{}; }

  void Note(const Raw& raw, bool vehicle) {
    ++draws;
    world_draws += vehicle ? 0u : 1u;
    Seen* slot = nullptr;
    for (uint32_t i = 0; i < count && !slot; ++i) {
      if (seen[i].raw == raw) slot = &seen[i];
    }
    if (!slot && count < kSlots) {
      slot = &seen[count++];
      *slot = {raw};
    }
    // A full table of the cars' lights must not shut the world's out.
    for (uint32_t i = 0; i < count && !slot && !vehicle; ++i) {
      if (seen[i].world == 0) {
        overflow += seen[i].draws;
        slot = &seen[i];
        *slot = {raw};
      }
    }
    if (!slot) {
      ++overflow;
      return;
    }
    ++slot->draws;
    slot->world += vehicle ? 0u : 1u;
  }

  // The value most draws carry, of the world's draws alone or of all; the later of two equals. Null: no draw.
  const Seen* Commonest(bool world_only) const {
    const Seen* best = nullptr;
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t n = world_only ? seen[i].world : seen[i].draws;
      if (n != 0 && (!best || n >= (world_only ? best->world : best->draws))) best = &seen[i];
    }
    return best;
  }
};

// The last world light, kept for the frames that have none. `scene` changes when the view's kind or the hour jumps.
template <class Raw>
struct Held {
  Raw raw{};
  uint64_t frame = 0;
  uint64_t scene = 0;
  bool valid = false;

  void Keep(const Votes<Raw>& votes, uint64_t now, uint64_t now_scene, bool garage) {
    const auto* world = garage ? nullptr : votes.Commonest(true);
    if (world) *this = {world->raw, now, now_scene, true};
  }
};

// The frame's light: in the garage the commonest of all draws; else the world's commonest; else the held world light of the
// same scene; else the commonest of all. False: the frame has no colour draw.
template <class Raw>
bool Pick(const Votes<Raw>& votes, const Held<Raw>& held, uint64_t now, uint64_t scene, bool garage, Raw* out, uint32_t* draws_with_it) {
  const auto* all = votes.Commonest(false);
  if (!all) return false;
  if (const auto* world = garage ? nullptr : votes.Commonest(true)) {
    *out = world->raw;
    *draws_with_it = world->world;
  } else if (!garage && held.valid && held.scene == scene && now - held.frame <= kHoldFrames) {
    *out = held.raw;
    *draws_with_it = 0;
  } else {
    *out = all->raw;
    *draws_with_it = all->draws;
  }
  return true;
}

}  // namespace mcla::gpu::ao_light
