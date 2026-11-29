#pragma once
// ===========================================================================
// MCLA GPU renderer -- the side mirrors' glass found without ray tracing
// ===========================================================================
// The side mirror overlay and the visibility rule both need to identify the player's two mirror glass draws. Every graphics
// card uses the same finder, a listener on CarFrame (car_frame.h). CarFrame is available on all
// GPU has (it feeds the car shadow map), reading the car's draws the way the ray traced scene does but keeping nothing of the ray traced scene.
//
//   LISTEN   OnPlayerDraw, inside CarFrame's call for a draw of the player's car: a small rigid draw of a class that may be a glass (mirror_glass_rules.h WhySkipped) whose mesh_key the cache does not
//            know is read once with the MeshReader, cleaned and measured (MeasurePatch), and cached by mesh_key; at most kReadsPerFrame a frame. A mesh already known costs one hash probe.
//   CHOOSE   Current(): from the frame's complete draw list, the draws whose cached mesh is a small flat patch, placed in the frame's view space, car_mirror::ChoosePair for the pair across the car,
//            then what the readers need (mirror_glass_rules.h Result: each glass's draw, pose in the view and in the world, box, rectangle on a reference picture, whether it is worth a view).
//            Chosen again in every frame from the cached numbers: there is no pair to lose when a draw is missing for a frame.
//   PUBLISH  to the render thread's readers through Current() / DrawOf(), and to the guest through mirror_glass_need.h (OnPresent: one relaxed atomic with a hold of kNeedHoldFrames, so the guest's
//            phase request does not flicker): MirrorView::BeginFrame (mirror_view.cpp) copies mirror_glass::SideNeed() into the
//            request it publishes to the guest once a frame (mirror_view_link.h Request::side_need), which hooks/rear_view.cpp reads.
//
// Interface for the mirror overlay and scene readers.
//   const mirror_glass::Result& Current()  the frame's answer; evaluated once per frame (again only if more draws arrived since), so a reader may call it at any step after the car's draws are in
// The overlay reads the last scene colour step. OnPresent publishes the result.
//   const car_frame::Draw* DrawOf(k)       glass k's draw in CarFrame::Current().draws (its host geometry, position element and matrix: valid until the frame's lists are submitted); null when
//                                          there is no pair.
//   Result::glass[k] k = 0 the glass on the left of the picture, 1 on the right.
//
// WHEN IT RUNS (mirror_setting.h): while the SIDE MIRRORS row's view runs (never where RT SIDE MIRRORS replaces it, never on the Low class under AUTO), or while the debug setting mcla_gpu_mirror_glass
// (live, default off) says so, on any card. While it is not running nothing is asked of CarFrame, nothing is read and nothing is published (the guest reads "no need"). It is not an effect switch for
// players: the row is.
//
// LOG ("[mirror glass]"): the first pair and every change of it (keys, areas, normals, separation, height, the widths on the picture: the CHECK of car_mirror_patch_rules.h for other cars), and a window
// every kLogEveryFrames frames (frames with a pair, with a need, why not, reads, skips, cache size).
//
// The finder reads at most kReadsPerFrame meshes per frame and drops duplicate glass patches.
//
//
//
//
//
//
//
//
// Threading: render thread only (the listener runs inside a draw's call on it); the published flag is one atomic the guest thread reads.
// ===========================================================================

#include <cstdint>

#include "car_frame.h"
#include "mirror_glass_need.h"
#include "mirror_glass_rules.h"

namespace mcla::gpu {

class MirrorGlass final : public car_frame::Listener {
 public:
  MirrorGlass() = default;
  ~MirrorGlass() override = default;
  MirrorGlass(const MirrorGlass&) = delete;
  MirrorGlass& operator=(const MirrorGlass&) = delete;

  // After CarFrame::Initialize (which clears the listeners). Never fails the renderer.
  void Initialize(CarFrame& car_frame);
  // Before CarFrame::Shutdown. The need is withdrawn (the guest reads "no need").
  void Shutdown();

  // The frame's start (Scene::BeginFrame), BEFORE CarFrame::BeginFrame: reads the setting; asks CarFrame to collect the next frame's draws while it is on.
  void BeginFrame();
  bool active() const { return active_; }

  // CarFrame's call for a draw of the player's car (the guest is held back: the read is only valid in here).
  void OnPlayerDraw(const car_frame::Draw& draw, const car_frame::MeshReader& reader) override;

  // The frame's answer (see above). With the finder off it is the empty result (not found).
  const mirror_glass::Result& Current();
  // Glass k's draw in this frame's list; null when there is no pair this frame.
  const car_frame::Draw* DrawOf(uint32_t k);

  // A guest present, BEFORE CarFrame::OnPresent clears the frame: evaluates, publishes the need, counts, logs, sweeps the cache.
  void OnPresent();

  size_t CachedMeshes() const { return finder_.cache().size(); }

 private:
  void Evaluate(const car_frame::Frame& frame);
  void LogPair(const mirror_glass::Result& r);
  void LogWindow();

  // One window of the log.
  struct Window {
    uint64_t first_frame = 0;
    uint32_t frames = 0;
    uint32_t found = 0;
    uint32_t needed = 0;
    uint64_t why[size_t(mirror_glass::Why::kCount)] = {};
    uint64_t skipped[size_t(mirror_glass::Skip::kCount)] = {};
    uint64_t draws = 0;
    uint64_t looked_at = 0;
    uint64_t measured = 0;
    uint64_t unreadable = 0;
    uint64_t deferred = 0;
    uint64_t waiting = 0;
    uint32_t patches_seen = 0;  // meshes measured in the window that are a patch
    size_t swept = 0;
  };

  CarFrame* car_frame_ = nullptr;
  bool ready_ = false;
  bool active_ = false;
  bool published_ = false;  // something other than "nothing" has been written to the atomic
  mirror_glass::Finder finder_;
  mirror_glass::NeedHold hold_;
  mirror_glass::Result result_;
  bool evaluated_ = false;
  uint64_t evaluated_frame_ = 0;
  size_t evaluated_draws_ = 0;
  bool evaluated_valid_ = false;
  uint64_t frame_ = 0;  // guest frames seen (the finder's clock)
  Window window_;
  uint64_t pair_keys_[2] = {};  // the pair last logged
  bool pair_logged_ = false;
  bool first_need_logged_ = false;
  uint64_t cabin_key_ = 0;
  mirror_glass::CabinWhy cabin_why_ = mirror_glass::CabinWhy::kOutsideCockpit;
  bool cabin_requested_ = false;
};

}  // namespace mcla::gpu
