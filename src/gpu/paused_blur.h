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
// AS THE CAMERA SAW IT. A chase camera moves with its car, so in play that car has almost no streak however fast it goes.
// What is shown is therefore the part's movement relative to the camera of the frame it was read in: its world motion, then
// the camera's (CameraMotion, from the same draw's constants). A car that holds its place in the picture stays sharp; one the
// camera runs past, after a crash or coming the other way, keeps its streak. It is put into the world through the play
// camera and stays one constant there, so the pause camera's swing and photo mode see the same thing.
//
// PARTS, NOT CARS. The game's stencil ID (1 to 23) belongs to a part of this frame (a body, a wheel), handed out in draw
// order. A part is therefore found again by where it stands. During play that is the middle of its draws' world positions.
//
// ONE ANSWER A PAUSE. An ID's draws are many pieces at different places, and which of them a paused frame draws changes
// (level of detail, culling, a photo camera that moves), though nothing in the world does. Their middle moves with that set,
// so it cannot say which part an ID is from one frame to the next. The first paused frame that shows a kept part finds it by
// the middle and notes the places of its draws; for the rest of the pause the ID that draws most of the same places is that
// part, and its streak does not change. Only the main view's draws count.
//
// WHAT IS KEPT. That movement in world coordinates (current point to where it was in the picture one frame earlier), about
// its own place, so it stays right when the photo camera turns or the part stands a little further on than where the motion was
// read. It is scaled to the console's shutter, a 30 fps frame, whatever the frame rate was.
//
// Pure: no Plume or ReXGlue, paused_blur_test.cpp builds on its own. Threading: render thread.
// ===========================================================================

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "temporal_math.h"

namespace mcla::gpu::paused_blur {

inline constexpr uint32_t kIds = 24;
inline constexpr double kShutterSeconds = 1.0 / 30.0;
// The longest a short frame's motion is stretched: a 240 fps frame to the shutter's length.
inline constexpr double kMaxStretch = 8.0;
// How near a part must stand to where it is expected. A car's wheels are about 1.4 m apart at the least.
inline constexpr double kMatchMetres = 1.0;
// How near a paused draw stands to the same draw of an earlier paused frame: in a paused game its world matrix does not change.
inline constexpr double kHeldMetres = 0.05;
// How near the middle of an ID that shares no draw with a part the pause has seen must be to be that part still.
inline constexpr double kRefindMetres = 0.5;
// The most draws of one part that are collected.
inline constexpr size_t kMaxDraws = 512;
// Faster than any car (540 km/h): a part that moved more than this in the frame read was respawned or teleported.
inline constexpr double kTopSpeed = 150.0;
// A camera that turned further than this in one frame cut to another view (cosine of 30 degrees).
inline constexpr double kCutCosine = 0.866;

// The camera's own movement over the frame before, from the blur draw's pixel constants in host order (256 x 4 floats):
// c8 to c11 this frame's view-projection, c69 the previous one to guest pixels, c62 the frame size. `out` takes a world
// point that stood still relative to the previous camera to where it stands relative to this one. The field of view does
// not enter. False when the constants hold no two cameras, or the camera cut (it moved faster than kTopSpeed or turned
// past kCutCosine).
bool CameraMotion(const float* host_bank, double step, temporal::Mat4* out);

// Whether a paused frame keeps the streak: with the player's MOTION BLUR on, and not switched off for comparison.
constexpr bool Keeps(bool keep_setting, bool motion_blur_disabled) { return keep_setting && !motion_blur_disabled; }

// Whether the vehicles' draws are collected: for the kept streak, or for the motion blur's log, which counts the vehicles
// a frame drew with the streak switched off too.
constexpr bool Collects(bool keeps, bool blur_log) { return keeps || blur_log; }

// Places, each with a set of bits, found again within kHeldMetres without comparing with every one of them: a car in view
// close up is hundreds of places, and every paused frame looks each of its draws up.
class PlaceTable {
 public:
  using At = std::array<double, 3>;
  void Clear();
  void Add(const At& at, uint32_t bits);
  // The bits of every place within kHeldMetres of `at`, together.
  uint32_t Near(const At& at) const;

 private:
  static constexpr uint32_t kBuckets = 1u << 13;
  static uint32_t BucketOf(int64_t x, int64_t y, int64_t z);
  struct Entry {
    At at;
    uint32_t bits;
    int32_t next;  // the next entry of this bucket, -1 for none
  };
  // Chains by the bucket of the cube that holds a place. Both keep their memory from one frame to the next.
  std::vector<int32_t> first_;
  std::vector<Entry> entries_;
};

class PausedBlur {
 public:
  // The frame's anchor has used the draws collected so far: the next draw starts a new set.
  void EndFrame() { done_ = true; }
  // A draw that writes the stencil IDs in `ids` (bit k), standing at `at` (its world matrix's translation).
  void NoteDraw(uint32_t ids, const double at[3]);
  uint32_t ids() const { return ids_; }

  // A frame of play. `motion[k]` for bit k of `valid` takes a world point of part k in this frame to where it was a frame
  // earlier; `camera` is CameraMotion's answer for the frame, nullptr when it had none (the parts then stay sharp);
  // `step` is the game time between the two, in seconds (a frame with none is ignored). A frame's motion is kept only once
  // another frame of play follows it: the last one before a menu holds the paused matrices.
  void Play(uint32_t valid, const temporal::Mat4* motion, const temporal::Mat4* camera, double step);
  // Drops what was kept (the streak is switched off).
  void Forget();

  // A paused frame: writes the kept motion into the slots c(69 + 4 k) of `host_bank` (256 x 4 floats in host order, the
  // slots already this frame's view-projection, as NeutralizeMotionBlur leaves them) for every part of this frame that is
  // found again. The others are not touched. Returns how many were written.
  // `held` false is the rule before "one answer a pause", for comparison: each frame's middles are matched anew.
  uint32_t Paused(float* host_bank, bool held = true);
  // Every ID's draws of this frame as distinct places with their counts, then the kept parts: for the blur's log.
  std::string Describe() const;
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
    bool camera_held = false;
    temporal::Mat4 camera;
    temporal::Mat4 motion[kIds];
    Places places;
  };
  using At = PlaceTable::At;
  struct Part {
    double at[3] = {};     // where it stands now
    double from[3] = {};   // where it stood when the motion was read
    temporal::Mat4 motion;  // in the world: where the part went, to follow it
    temporal::Mat4 seen;    // relative to the camera: the streak
    double step = 0.0;
    bool held = false;  // a paused frame has seen it: `paused` and `draws` stand until play goes on
    double paused[3] = {};
    std::vector<At> draws;  // the places of its draws when the pause first saw it
  };
  // Which kept part each ID of this paused frame draws, and where the part stands.
  struct Found {
    const Part* part = nullptr;
    double at[3] = {};
  };
  void FindByMiddles(Found (&found)[kIds]);
  void FindByPlaces(Found (&found)[kIds]);
  // The middle (component-wise median) of the places of part k's draws. False when it had none.
  bool Centre(const Places& places, uint32_t ids, uint32_t k, double out[3]);
  // The first paused frame after play: parts_ from the two frames put aside, which are then done with.
  void Settle();

  Places places_;
  uint32_t ids_ = 0;
  bool done_ = false;
  Frame older_;
  Frame newest_;
  std::vector<Part> parts_;  // what a pause shows: the motion of the frame before the newest, placed where the newest has it
  uint64_t middles_ = 0;
  std::vector<double> scratch_;  // for a middle
  PlaceTable seen_;              // one ID's places of this frame, to take each once
  PlaceTable signatures_;        // the places of the held parts, a bit a part
  bool signatures_stale_ = true;
};

}  // namespace mcla::gpu::paused_blur
