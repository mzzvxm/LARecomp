#pragma once
// ===========================================================================
// MCLA GPU renderer -- the motion blur of a car that was moving when the game was paused
// ===========================================================================
// The console keeps a moving car's streak in the pause menu and photo mode. Here the game cannot be asked for it: in a
// paused game its per-vehicle matrices (cut_request.h) no longer describe the cars (mostly one common matrix for every
// vehicle, another each frame), and the same already holds on the last frame before the menu flag shows. So the renderer
// keeps each vehicle part's motion from the frame of play before that last one, and writes it into the paused blur draw.
//
// NOTHING IS WORKED OUT WHILE DRIVING. A frame of play only puts the places and matrices of the last two frames aside; the
// first paused frame finds where each part stands and which motion is its own.
//
// PARTS, NOT CARS. The game's stencil ID (1 to 23) belongs to a part of this frame (a body, a wheel), handed out in draw
// order. A part is therefore found again by where it stands: the middle of its draws' world positions.
//
// WHAT IS KEPT. The part's motion in world coordinates (current point to its place one frame earlier), about its own
// place, so it stays right when the photo camera turns or the part stands a little further on than where the motion was
// read. It is scaled to the console's shutter, a 30 fps frame, whatever the frame rate was.
//
// Pure: no Plume or ReXGlue, paused_blur_test.cpp builds on its own. Threading: render thread.
// ===========================================================================

#include <cstdint>
#include <vector>

#include "temporal_math.h"

namespace mcla::gpu::paused_blur {

inline constexpr uint32_t kIds = 24;
inline constexpr double kShutterSeconds = 1.0 / 30.0;
// The longest a short frame's motion is stretched: a 240 fps frame to the shutter's length.
inline constexpr double kMaxStretch = 8.0;
// How near a part must stand to where it is expected. A car's wheels are about 1.4 m apart at the least.
inline constexpr double kMatchMetres = 1.0;
// The most draws of one part that are collected.
inline constexpr size_t kMaxDraws = 512;
// Faster than any car (540 km/h): a part that moved more than this in the frame read was respawned or teleported.
inline constexpr double kTopSpeed = 150.0;

// Whether a paused frame keeps the streak: with the player's MOTION BLUR on, and not switched off for comparison.
constexpr bool Keeps(bool keep_setting, bool motion_blur_disabled) { return keep_setting && !motion_blur_disabled; }

class PausedBlur {
 public:
  // The frame's anchor has used the draws collected so far: the next draw starts a new set.
  void EndFrame() { done_ = true; }
  // A draw that writes the stencil IDs in `ids` (bit k), standing at `at` (its world matrix's translation).
  void NoteDraw(uint32_t ids, const double at[3]);
  uint32_t ids() const { return ids_; }

  // A frame of play. `motion[k]` for bit k of `valid` takes a world point of part k in this frame to where it was a frame
  // earlier; `step` is the game time between the two, in seconds (a frame with none is ignored). A frame's motion is kept
  // only once another frame of play follows it: the last one before a menu holds the paused matrices.
  void Play(uint32_t valid, const temporal::Mat4* motion, double step);
  // Drops what was kept (the streak is switched off).
  void Forget();

  // A paused frame: writes the kept motion into the slots c(69 + 4 k) of `host_bank` (256 x 4 floats in host order, the
  // slots already this frame's view-projection, as NeutralizeMotionBlur leaves them) for every part of this frame that is
  // found again. The others are not touched. Returns how many were written.
  uint32_t Paused(float* host_bank);
  // How many part middles have been worked out: none by a frame of play.
  uint64_t middles() const { return middles_; }

 private:
  using Places = std::vector<double>[kIds][3];
  // A frame of play put aside until a pause asks for it.
  struct Frame {
    bool held = false;
    uint32_t ids = 0;
    uint32_t valid = 0;
    double step = 0.0;
    temporal::Mat4 motion[kIds];
    Places places;
  };
  struct Part {
    double at[3] = {};     // where it stands now
    double from[3] = {};   // where it stood when the motion was read
    temporal::Mat4 motion;
    double step = 0.0;
  };
  // The middle (component-wise median) of the places of part k's draws. False when it had none. Reorders them.
  bool Centre(Places& places, uint32_t ids, uint32_t k, double out[3]);
  // The first paused frame after play: parts_ from the two frames put aside, which are then done with.
  void Settle();

  Places places_;
  uint32_t ids_ = 0;
  bool done_ = false;
  Frame older_;
  Frame newest_;
  std::vector<Part> parts_;  // what a pause shows: the motion of the frame before the newest, placed where the newest has it
  uint64_t middles_ = 0;
};

}  // namespace mcla::gpu::paused_blur
