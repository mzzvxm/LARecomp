#pragma once
// ===========================================================================
// MCLA GPU renderer -- the car model walk: every car in the game from its own model data, checked against the frame's draws (debug, log only)
// ===========================================================================
// The ray tracing scene finds cars the camera has not drawn by walking their model data (car_model_walk_rules.h: vehicle -> entity ->
// model info -> model set -> part table -> drawable -> LOD -> model -> geometry -> vertex / index buffers, bone index and palette, paint) and the PROOF that it
// reads what a draw reads: for the cars the camera does see, each walked geometry is matched to the DrawRecords the frame captured (the GPU header words of its
// buffers are the draw's vertex fetch constant and the device's index buffer), and for the cars it does not, the walk says how many geometries it found and
// whether their buffers are resident. Nothing is built from the walked data (phase 2), nothing is written in the guest, and the existing draw and kit paths
// are untouched: this class only reads, and only while mcla_gpu_car_model_walk is above 0.
//
// HOW A FRAME RUNS (all on the render thread; CarFrame calls it):
//   StartFrame(frame)       decides whether this frame is a walk frame (every N-th guest frame, N = mcla_gpu_car_model_walk), and clears the frame's notes
//   OnVehicleDraw(...)      for every main-view draw that writes a vehicle stencil ID, inside the draw's call (the guest is held back): the draw's buffers are noted
//                           (DrawKey); the FIRST call of a walk frame also walks the cars: the player's vehicle (the global), the vehicles of the renderer's slot-7
//                           client (the game's list of mcCarModel items), and the vehicles the guest-thread tap saw Vehicle::Draw called with (car_model_walk_tap.h)
//   FinishFrame()           at the guest present: MatchFrame (car_model_walk_rules.h) and the log lines
//
// THE HOOK: Vehicle::Draw (0x82360518) at its second instruction, 0x8236051C (the existing midasm hook Patch_RearViewCarPhase, r3 = the vehicle, r4 = the
// phase), calls car_model_walk::tap::NoteVehicle. Vehicle::Draw runs for EVERY vehicle in every phase, also for a car whose draws the game culls (phase 0x200
// is the visibility and LOD update), so a culled car is seen. The entry itself carries Hook_SquashSelectVehicle (one hook per address), so no new hook and no
// codegen change is needed.
//
// THE LOG ([car model walk], one header line and one line per car, every N frames): for a drawn car matched / walked-only / drawn-only counts of its in-use
// geometries; for a culled one the geometries found and whether their buffers look resident (the part entry's load state is 3, the data is readable, the
// indices are in range, the positions are finite).
// ===========================================================================

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "car_lamp_body.h"
#include "car_model_parts_rt_rules.h"
#include "car_model_rt_rules.h"
#include "car_model_traffic_rules.h"
#include "car_model_walk_rules.h"
#include "car_model_walk_tap.h"
#include "car_model_wheel_rules.h"
#include "car_rt_instances_rules.h"
#include "temporal_math.h"

namespace larecomp::gpu::car_lights {
struct CarLightsFrame;
}
namespace larecomp::gpu::neon_light {
struct NeonCar;
}

namespace mcla::gpu {

class DrawView;
struct XenosState;
namespace car_mesh {
struct PlayerVehicle;
}

namespace car_model_walk {

class GuestReader;  // car_model_walk.cpp: the bounds-checked reader of guest memory the walks use

// mcla_gpu_car_model_walk: 0 = off, N = walk and log every N-th guest frame.
uint32_t Interval();
bool ReadMainViewEye(std::array<double, 3>& eye);
void ReadLampBodies(const larecomp::gpu::car_lights::CarLightsFrame& lamps, car_lamp_body::Body* bodies);
car_lamp_body::NeonBody ReadNeonBody(const larecomp::gpu::neon_light::NeonCar& car);

// ---------------------------------------------------------------------------
// PRODUCTION (RT-MODEL-CARS phase 2): the cars of the ray traced scene from the cars' own model data
// ---------------------------------------------------------------------------
// The scene asks for it with its other cars. Main draws walk the cars near the selection origin while guest memory can be read.
// The structure of a car's walk is cached per vehicle and made
// again every car_model_rt::kRewalkFrames frames or when the model set, the lods, the part variants or the draw flags change; every frame the part matrices of
// the geometries the scene takes are read and placed (car_model_rt_rules.h: the five hypotheses, the one the calibration chose against the frame's own draws).
// The same call hands the scene the cars to stage (WalkedCar::staging) and a MeshSource, which reads a geometry's triangles out of guest memory while the
// guest is held back. At the history trigger the scene calls Resolve: which walked cars the frame drew (the draw path keeps those), the calibration and the proof.
struct Production {
  bool on = false;
  car_rt_instances::Limits limits;
  car_model_rt::Mode mode = car_model_rt::Mode::kOff;
  // RT-MODEL-PARTS: the traffic and parked cars (the renderer's ambient client's items) are walked too, within this many (0: none; car_model_parts_rt_rules.h TrafficCarsFor),
  // and the racers' wheels (the wheel manager's tyre and rim, placed four times) are part of every racer's walk.
  uint32_t traffic_cars = 0;
  bool wheels = true;
  bool independent = false;
};

// One car of a production walk.
struct WalkedCar {
  uint32_t vehicle = 0;
  uint32_t ambient_car = 0;  // the ambient manager's car object, distinct from its render item
  bool is_player = false;
  bool visible = false;       // the game's +116 at the walk: the main view shows it
  bool drawn = false;         // Resolve: a draw of the frame is one of its geometries
  bool traffic = false;       // a traffic or parked car: `vehicle` is its render item (the walker's key), `walk` the one drawable of its model
  bool unclaimed = false;     // parked-car ray tracing: the main view shows it and no draw is its (a parked car writes no vehicle stencil ID): walked, staged and placed like a hidden car
  bool staging = false;       // the scene is to stage this car's meshes: near, not visible, within the class's count (and a spare)
  bool root_pose_checked = false;  // this racer's pose was checked against its own render matrix
  car_model_rt::Pose pose_used = car_model_rt::kDefaultPose;
  double position[3] = {};    // the entity's world matrix row 3
  double distance = 0.0;      // from the player's vehicle, metres
  int32_t min_lod = 1;        // the lod floor it was walked with: 0 for a car the main view shows (to be checked against its draws), 1 for the others
  car_model_rt::PaintColour paint;
  std::shared_ptr<const CarWalk> walk;           // the cached structure (shared with the walker's cache)
  std::vector<car_model_rt::Part> parts;         // the geometries the scene takes, largest first, with their placements of this frame
  std::vector<car_model_rt::PoseSet> poses;      // for the calibration (only in the frames that calibrate): one per (part entry, bone)
  std::vector<int32_t> pose_of_geometry;         // by geometry index into `walk->geometries`: the place in `poses`, -1 none
  // RT-MODEL-PARTS. A racer: the four wheels' matrices read in the walk's call (in the frames that place the car's parts or calibrate: wheels_read). A traffic car: its pose
  // data (the root and the bones of its item's block, the car's render-copy matrix), and the raw palette colour for the log (unused: its meaning is not known).
  bool wheels_read = false;
  car_model_walk::WheelMatrices wheel_matrices;
  bool pose_read = false;
  car_model_walk::TrafficPoseData traffic_pose;
  car_model_walk::AmbientColour colour;
  uint32_t car_type = 0;       // a traffic car's type object
  int32_t item_lod = -1;       // a traffic car's item lod (negative: outside the main view)
  car_model_parts::Composition composition;  // what `parts` hold by kind
  uint32_t wheels_held = 0;    // wheel geometries not placed this frame for want of a wheel pose that fits the draws
};

// What a listener may call inside CarFrame's Listener::OnWalkedCars (the guest is held back there): the triangles of a geometry of a walked car.
class MeshSource {
 public:
  virtual ~MeshSource() = default;
  virtual car_model_rt::MeshProblem Read(const CarWalk& walk, uint32_t geometry, std::vector<float>* positions, std::vector<uint32_t>* indices,
                                         car_model_rt::MeshRead* info) const = 0;
};

// What the proof and the calibration found in one Resolve (for the scene's log).
struct ProofReport {
  car_rt_memory::DrawOwners draw_owners = {};
  bool ran = false;               // the pairs were compared in this call
  uint32_t pairs = 0;             // matched (geometry, draw) pairs compared in the view space with the chosen pose
  double mean = 0.0, worst = 0.0; // metres, in the view space of the top level
  double basis_worst = 0.0;
  uint32_t cars = 0;              // walked cars with pairs
  bool player_included = false;
  uint32_t walked_cars = 0;       // cars in this frame's walk
  uint32_t drawn_cars = 0;        // ... that the frame draws
  // RT-MODEL-PARTS: the wheels' and the traffic's placement against the draws (pairs of a walked geometry and the draw of it, in the view space of the top level)
  uint32_t wheel_pairs[2] = {};   // tyre, rim
  double wheel_mean[2] = {}, wheel_worst[2] = {};
  uint32_t traffic_pairs = 0;
  double traffic_mean = 0.0, traffic_worst = 0.0;
  uint32_t traffic_walked = 0;    // traffic cars in this frame's walk
  uint32_t traffic_drawn = 0;     // ... that the frame draws
  // parked-car ray tracing: the traffic cars the main view shows, how many of them nothing claimed (no draw of the frame is theirs and the draw path keeps no car at their place), and how many
  // the draw path's car at their place claimed although no draw matched their geometries (the same model's moving car beside them).
  uint32_t traffic_shown = 0;
  uint32_t traffic_unclaimed = 0;
  uint32_t traffic_by_place = 0;
};

// How the game's paint colours are made into the colour another car shows in the reflection (the settings mcla_gpu_car_rt_paint_gamma and mcla_gpu_car_rt_paint_lit, car_model_rt_rules.h
// PaintTuning): read now, so a change applies to the next frame.
car_model_rt::PaintTuning CurrentPaintTuning();

class Walker {
 public:
  Walker();
  ~Walker();
  // True while the debug setting is on; also publishes it to the guest-thread tap (call it once a frame: CarFrame::BeginFrame). The frames then collect.
  bool Wanted();
  // A collecting frame starts at guest frame `guest_frame` (CarFrame::StartFrame).
  void StartFrame(uint64_t guest_frame, bool collecting);
  // This is a walk frame (the debug log) or a producing one: OnVehicleDraw wants the draws.
  bool active() const { return active_ || production_frame_; }
  // A main-view draw that writes the vehicle stencil ID `id`, inside the draw's call.
  // `world`: the draw's own model-to-world where the caller made it (a rigid draw), for the placement check; null otherwise.
  void OnVehicleDraw(const DrawView& view, const XenosState& state, uint32_t id, const temporal::Mat4* world = nullptr);
  // The guest present: compare and log.
  void FinishFrame();
  // The renderer shuts down.
  void Shutdown();

  // --- production ---
  // What the scene wants for the NEXT frame (call it in every frame it is wanted, as CarFrame::RequestOtherCars): StartFrame takes it.
  void SetProduction(const Production& wanted) { production_next_ = wanted; }
  // Production reads model data while the guest is held back in a main draw.
  bool producing() const { return production_frame_; }
  void PrepareProduction(const car_mesh::PlayerVehicle& player, const std::vector<car_rt_memory::VehicleRead>& vehicles,
                         const double* selection_eye, bool camera);
  void SaveCameraProduction();
  void RestoreCameraProduction();
  const std::vector<WalkedCar>& walked() const { return walked_cars_; }
  const MeshSource& mesh_source() const;
  // The history trigger: marks the walked cars the frame draws, calibrates the pose against the draws of the cars the camera sees (the player's included) and
  // checks the chosen pose in the view space of the top level (`view`, `flip_z` as the scene's instances take them). The scene reads walked() after it.
  // parked-car ray tracing: `kept` are the cars the draw path kept in this frame (CarFrame's other cars): a shown traffic car with a kept car at its place is claimed, and so is one a draw matched; a shown
  // traffic car nothing claims is `unclaimed` in the next frames (car_model_rt_rules.h UnclaimedTracker). Null: the draws alone say.
  ProofReport Resolve(const temporal::Mat4& view, bool flip_z, const std::vector<car_rt_instances::OtherCar>* kept = nullptr);
  // The pose the placements are made with, and how it was chosen.
  car_model_rt::Pose pose() const { return calibration_.decided() ? calibration_.chosen() : car_model_rt::kDefaultPose; }
  const car_model_rt::PoseCalibration& calibration() const { return calibration_; }
  // RT-MODEL-PARTS: the wheels' calibration (a hypothesis per kind), the traffic's, and what the last production walk found of the traffic.
  const car_model_parts::WheelCalibration& wheel_calibration() const { return wheel_calibration_; }
  const car_model_parts::TrafficCalibration& traffic_calibration() const { return traffic_calibration_; }
  struct TrafficScan {
    bool renderer = false, client = false;
    uint32_t models = 0;        // model nodes in the client's list (one a car type; the items hang under them)
    uint32_t items = 0;         // render items in the client's lists
    uint32_t unreadable = 0;    // ... that were not read (their car or model word, or the car's matrix)
    uint32_t in_range = 0;      // ... whose car is within the scan radius
    uint32_t rejected = 0;      // ... of those the draw would not take (disabled, flags) or whose car has no pose
    uint32_t visible = 0;       // ... of those the main view shows (the item's lod is not negative)
    uint32_t unclaimed = 0;     // ... of those shown, the ones nothing claimed in the last frames: walked like a hidden car
    uint32_t block_missing = 0; // near cars the main view does not show whose bone block could not be read
    uint32_t self_checked = 0;  // cars placed by the check against the car's own matrix (no draw has confirmed the pose; car_model_parts_rt_rules.h TrafficSelfCheck)
  };
  const TrafficScan& traffic_scan() const { return traffic_scan_; }
  // What the last production walk cost on the render thread (microseconds).
  double last_walk_microseconds() const { return walk_microseconds_; }
  // The caps and the mode of this frame (as StartFrame took them).
  const Production& production() const { return production_now_; }

 private:
  struct Found {
    uint32_t vehicle = 0;
    uint32_t sources = 0;  // kFromPlayer | kFromList | kFromTap (car_model_walk.cpp)
    uint32_t phases = 0;   // the phases the tap saw it drawn in since the last walk
    uint32_t vtable = 0;   // [vehicle + 0]: 0x82047B14 for mcCarModel (Vehicle::Draw is its slot 2)
  };
  struct Racer {
    bool known = false;      // the nearest opponent manager racer: its matrix is this far from the vehicle's
    double distance = 0.0;
    uint32_t racer = 0;      // its object
  };
  struct ListScan {
    bool renderer = false, client = false;
    uint32_t types = 0, instances = 0;
    uint32_t client_object = 0, client_mask = 0;
    bool ambient_renderer = false, ambient_client = false, ambient_truncated = false;  // the traffic client (RT-MODEL-PARTS)
    uint32_t ambient_items = 0, ambient_unreadable = 0;
    uint32_t ambient_models = 0, ambient_flat = 0, ambient_foreign = 0, ambient_mismatched = 0;  // the client's list: model nodes, items that are nodes themselves, nodes that are neither, items whose model word is another node
    uint32_t ambient_fail[car_model_walk::kAmbientFailCount] = {};  // the unreadable items by AmbientFail
    std::vector<std::string> ambient_samples;                       // the words of the first unreadable items (for the log)
  };

  void RunWalk();
  // The traffic part of the production walk: appends the traffic and parked cars near the player to walked_cars_ (guest memory read in the draw's call).
  void AddTraffic(const GuestReader& mem, const Production& prod, const double origin[3], double scan, uint32_t min_indices, uint32_t per_car);
  // The calibration and the proof of the wheels' and the traffic's placements against the draws of the frame (in the frames that calibrate).
  void ResolveParts(const std::vector<const CarWalk*>& usable, const std::vector<uint32_t>& index_of, const car_model_rt::Assignment& assigned, const temporal::Mat4& view,
                    bool flip_z, ProofReport* report);
  class Source;
  struct Cached {
    std::shared_ptr<CarWalk> walk;
    car_model_rt::WalkSignature signature;
    std::vector<uint32_t> picks;
    uint64_t last_frame = 0;
    car_model_walk::AmbientColour colour;  // a traffic car's raw palette colour (log only)
  };
  void NoteDraw(const DrawView& view, const XenosState& state, uint32_t id, const temporal::Mat4* world);
  car_model_rt::UnclaimedTracker& Claims() { return production_now_.independent ? camera_claims_ : claims_; }
  void LogSamples(const CarWalk& car, const CarMatch& match, uint32_t car_index, const FrameMatch& frame);
  // The debug walk's lines about the wheels of a racer and the item and pose of a traffic car (RT-MODEL-PARTS).
  void LogParts(const CarWalk& car, const Found& found, uint32_t car_index, uint32_t found_index, const FrameMatch& frame);

  bool active_ = false;
  bool walked_ = false;
  // production
  Production production_next_, production_now_;
  bool production_frame_ = false;
  bool production_walked_ = false;
  std::vector<WalkedCar> walked_cars_;
  std::unordered_map<uint32_t, Cached> cache_;
  car_model_rt::PoseCalibration calibration_;
  car_model_parts::WheelCalibration wheel_calibration_;
  car_model_parts::TrafficCalibration traffic_calibration_;
  TrafficScan traffic_scan_;
  std::vector<WalkedCar> camera_walked_cars_;
  TrafficScan camera_traffic_scan_;
  bool camera_walk_saved_ = false;
  double camera_walk_microseconds_ = 0.0;
  car_model_rt::UnclaimedTracker claims_;  // parked-car ray tracing: which shown traffic cars no draw claims
  car_model_rt::UnclaimedTracker camera_claims_;
  bool parked_on_ = true;                  // mcla_gpu_car_rt_parked_cars, latched once a frame
  uint64_t wheel_proof_log_frame_ = 0, traffic_proof_log_frame_ = 0;
  uint32_t wheel_proof_logs_ = 0, traffic_proof_logs_ = 0;
  uint64_t traffic_selfcheck_log_frame_ = 0;
  uint32_t traffic_selfcheck_logs_ = 0;
  uint64_t last_calibration_frame_ = 0;
  bool calibrating_ = false;
  std::unique_ptr<Source> source_;
  uint64_t proof_log_frame_ = 0;
  uint64_t proof_pairs_total_ = 0;
  uint32_t proof_logs_ = 0;
  uint32_t pair_samples_logged_ = 0;
  uint64_t frame_ = 0;
  uint32_t walks_logged_ = 0;
  bool options_read_ = false;
  Options options_;
  std::vector<Found> found_;
  std::vector<Racer> racers_;
  std::vector<car_model_walk::AmbientItem> ambient_;           // by found_: a traffic car's item as read (the others': not ok)
  std::vector<car_model_walk::WheelMatrices> wheel_mats_;      // by found_: a vehicle's four wheels' matrices
  std::vector<car_model_walk::TrafficPoseData> traffic_poses_; // by found_: a traffic car's root and bones
  std::vector<car_model_walk::AmbientColour> ambient_colour_;  // by found_: a traffic car's raw palette colour
  std::vector<CarWalk> cars_;
  std::vector<DrawKey> draws_;
  uint32_t draws_proxy_ = 0;
  uint32_t draws_no_key_ = 0;       // a draw with inline vertices or no vertex fetch: not a model's
  uint32_t draws_dropped_ = 0;
  uint32_t player_vehicle_ = 0;
  double player_position_[3] = {};
  bool player_position_known_ = false;
  ListScan list_;
  uint32_t tap_vehicles_ = 0, tap_dropped_ = 0;
  uint64_t tap_calls_total_ = 0;
  std::array<uint8_t, tap::kSlots> idle_{};
  double walk_microseconds_ = 0.0;
  std::string note_;
};

}  // namespace car_model_walk
}  // namespace mcla::gpu
