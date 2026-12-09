// The scene's cars as a script of native calls: see car_spawn.h.

#include "car_spawn.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace mc::cinematic {

const char* NativeName(Native native) {
    switch (native) {
        case Native::kNone: return "none";
        case Native::kLookupCar: return "LookupCar";
        case Native::kHostCarName: return "car table name";
        case Native::kNumProfiles: return "LocalOptions_GetNumValidVehicleProfiles";
        case Native::kCurrentProfile: return "LocalOptions_GetCurrentVehicleProfileIndex";
        case Native::kGetProfile: return "LocalOptions_GetVehicleProfile";
        case Native::kCreateOpponent: return "OpponentManager_CreateOpponent";
        case Native::kLoadOpponent: return "OpponentManager_LoadOpponent";
        case Native::kLoadOpponentByConfig: return "OpponentManager_LoadOpponentByCarConfig";
        case Native::kAddOpponent: return "OpponentManager_AddOpponentToWorld";
        case Native::kGetLoadState: return "Racer_GetLoadState";
        case Native::kIsCarStreamed: return "Racer_IsCarStreamed";
        case Native::kActivate: return "Racer_Activate";
        case Native::kLockStreaming: return "Racer_SetStreamingLockedIn";
        case Native::kTeleport: return "Racer_Teleport";
        case Native::kGetPosition: return "Racer_GetPosition";
        case Native::kDeleteOpponent: return "OpponentManager_DeleteOpponent";
        case Native::kChangeCarByConfig: return "Racer_ChangeCarByConfig";
        case Native::kChangePlayerModel: return "stock player config";
        case Native::kVerifyPlayerModel: return "verify stock player model";
        case Native::kCreateBrain: return "BrainFactory_CreateBrainCruising";
        case Native::kBrainSetSpeed: return "BrainCruising_SetSpeed";
        case Native::kBrainSetDestSpeed: return "BrainCruising_SetDestSpeed";
        case Native::kBrainSetLooping: return "BrainCruising_SetLooping";
        case Native::kBrainAppendDest: return "BrainCruising_AppendDest";
        case Native::kBrainDrive: return "BrainCruising_DriveToNearestRail";
        case Native::kBrainReached: return "BrainCruising_HasReachedGoal";
        case Native::kBrainStop: return "BrainCruising_RemoveFromTraffic";
        case Native::kDeleteBrain: return "BrainFactory_DeleteBrain";
        case Native::kAddAmbient: return "AmbientMgr_AddAmbientToLayout";
        case Native::kRemoveAmbient: return "AmbientMgr_RemoveAmbientFromLayout";
    }
    return "?";
}

namespace {

constexpr uint32_t kLoadStateStreamed = 3;  // Racer_GetLoadState: 0 until the add, then 3

std::string Fmt(const char* format, int a) {
    char buf[160];
    std::snprintf(buf, sizeof(buf), format, a);
    return buf;
}

}  // namespace

// ================================================================================================================ Spawner

void Spawner::Start(const CarCommand& cmd) {
    cmd_ = cmd;
    stage_ = cmd.source == CarSource::kModel ? Stage::kLookup : Stage::kNumProfiles;
    waiting_ = false;
    not_before_ = 0;
    added_ = false;
    want_delete_ = false;
    name_ptr_ = config_ = opp_ = 0;
    index_ = -1;
    failure_.clear();
}

void Spawner::RequestDelete() {
    want_delete_ = true;
    // Nothing exists in the game before the create: the spawn is simply dropped.
    if (!waiting_ && stage_ <= Stage::kGetProfile) stage_ = Stage::kGone;
}

void Spawner::MarkLost() {
    if (stage_ != Stage::kDeleting && stage_ != Stage::kGone && failure_.empty()) failure_ = "the game no longer has the car (the world was rebuilt)";
    stage_ = Stage::kGone;
    waiting_ = false;
}

void Spawner::Fail(const std::string& why) {
    if (failure_.empty()) failure_ = why;
    if (added_) {
        // In the world: give the node back through the delete the game knows.
        want_delete_ = true;
        stage_ = Stage::kDelete;
        not_before_ = now_;
    } else {
        stage_ = Stage::kGone;
    }
}

const char* Spawner::StageName() const {
    switch (stage_) {
        case Stage::kLookup: return "lookup";
        case Stage::kHostName: return "name";
        case Stage::kNumProfiles: return "garage count";
        case Stage::kGetProfile: return "garage profile";
        case Stage::kCreate: return "create";
        case Stage::kLoad: return "load";
        case Stage::kAdd: return "add";
        case Stage::kStreamState: return "streaming";
        case Stage::kStreamed: return "streamed";
        case Stage::kActivate: return "activate";
        case Stage::kLock: return "lock";
        case Stage::kTeleport: return "place";
        case Stage::kVerify: return "verify";
        case Stage::kReady: return "ready";
        case Stage::kDelete: return "delete";
        case Stage::kDeleting: return "deleting";
        case Stage::kGone: return "gone";
    }
    return "?";
}

Call Spawner::Poll(int64_t now) {
    now_ = now;
    Call c;
    if (waiting_ || stage_ == Stage::kGone || now < not_before_) return c;

    if ((stage_ == Stage::kStreamState || stage_ == Stage::kStreamed) && now - added_ms_ > timing_.stream_timeout_ms) {
        Fail(Fmt("the car was not streamed in %d s after it was added to the world", static_cast<int>(timing_.stream_timeout_ms / 1000)));
        if (stage_ == Stage::kGone) return c;
    }
    if (stage_ == Stage::kReady && want_delete_ && now - ready_ms_ >= timing_.delete_hold_ms) stage_ = Stage::kDelete;

    c.racer = opp_;
    for (int k = 0; k < 3; ++k) c.position[k] = cmd_.position[k];
    c.heading_native = NativeHeadingDeg(cmd_.heading);
    switch (stage_) {
        case Stage::kLookup:
            c.native = Native::kLookupCar;
            c.text = cmd_.model;
            break;
        case Stage::kHostName:
            c.native = Native::kHostCarName;
            c.index = index_;
            break;
        case Stage::kNumProfiles:
            c.native = Native::kNumProfiles;
            break;
        case Stage::kGetProfile:
            c.native = Native::kGetProfile;
            c.index = cmd_.slot;
            break;
        case Stage::kCreate:
            c.native = Native::kCreateOpponent;
            SetPaint(&c);
            break;
        case Stage::kLoad:
            c.native = cmd_.source == CarSource::kModel ? Native::kLoadOpponent : Native::kLoadOpponentByConfig;
            c.ptr = cmd_.source == CarSource::kModel ? name_ptr_ : config_;
            SetPaint(&c);
            break;
        case Stage::kAdd:
            c.native = Native::kAddOpponent;
            SetPaint(&c);
            break;
        case Stage::kStreamState:
            c.native = Native::kGetLoadState;
            break;
        case Stage::kStreamed:
            c.native = Native::kIsCarStreamed;
            break;
        case Stage::kActivate:
            c.native = Native::kActivate;
            break;
        case Stage::kLock:
            c.native = Native::kLockStreaming;
            break;
        case Stage::kTeleport:
            c.native = Native::kTeleport;
            break;
        case Stage::kVerify:
            c.native = Native::kGetPosition;
            break;
        case Stage::kDelete:
            c.native = Native::kDeleteOpponent;
            break;
        case Stage::kDeleting:
            stage_ = Stage::kGone;  // the manager had its time to clean up
            return c;
        case Stage::kReady:
        case Stage::kGone:
            return c;
    }
    waiting_ = c.native != Native::kNone;
    return c;
}

void Spawner::Report(const Outcome& o) {
    waiting_ = false;
    if (!o.called) {
        failure_ = "a native of the spawn could not be called (no guest thread, no such function, or no block for the context)";
        stage_ = Stage::kGone;
        return;
    }
    const uint32_t ret = o.ret_written ? o.ret : 0;
    const int64_t gap = timing_.gap_ms;
    switch (stage_) {
        case Stage::kLookup:
            index_ = static_cast<int32_t>(ret);
            if (index_ < 0) Fail("the game's car table has no car called '" + cmd_.model + "'");
            else stage_ = Stage::kHostName;
            break;
        case Stage::kHostName:
            name_ptr_ = ret;
            if (!name_ptr_) Fail("the car table has no name for index " + std::to_string(index_));
            else stage_ = Stage::kCreate;
            break;
        case Stage::kNumProfiles: {
            const int n = static_cast<int32_t>(ret);
            if (cmd_.slot >= n) Fail("garage slot " + std::to_string(cmd_.slot) + " does not exist (the save has " + std::to_string(n) + ")");
            else stage_ = Stage::kGetProfile;
            break;
        }
        case Stage::kGetProfile:
            config_ = ret;
            if (!config_) Fail("the garage gave no car for slot " + std::to_string(cmd_.slot));
            else stage_ = Stage::kCreate;
            break;
        case Stage::kCreate:
            opp_ = ret;
            if (!opp_) Fail("the opponent manager has no free node (OpponentManager_CreateOpponent gave 0)");
            else {
                stage_ = Stage::kLoad;
                not_before_ = now_ + gap;
            }
            break;
        case Stage::kLoad:
            stage_ = Stage::kAdd;
            not_before_ = now_ + timing_.load_to_add_ms;
            break;
        case Stage::kAdd:
            added_ = true;
            added_ms_ = now_;
            stage_ = Stage::kStreamState;
            not_before_ = now_ + gap;
            break;
        case Stage::kStreamState:
            if (ret == kLoadStateStreamed) stage_ = Stage::kStreamed;
            else not_before_ = now_ + timing_.stream_poll_ms;
            break;
        case Stage::kStreamed:
            if ((ret & 0xFF) != 0) {
                stage_ = Stage::kActivate;
                not_before_ = now_ + gap;
            } else {
                stage_ = Stage::kStreamState;
                not_before_ = now_ + timing_.stream_poll_ms;
            }
            break;
        case Stage::kActivate:
            stage_ = Stage::kLock;
            not_before_ = now_ + gap;
            break;
        case Stage::kLock:
            stage_ = Stage::kTeleport;
            not_before_ = now_ + timing_.lock_to_teleport_ms;
            break;
        case Stage::kTeleport:
            stage_ = Stage::kVerify;
            not_before_ = now_ + gap;
            break;
        case Stage::kVerify:
            stage_ = Stage::kReady;
            ready_ms_ = now_;
            break;
        case Stage::kDelete:
            stage_ = Stage::kDeleting;
            not_before_ = now_ + timing_.delete_settle_ms;
            break;
        default:
            break;
    }
}

// ================================================================================================================ Dresser

void Dresser::Dress(int slot) {
    Request req;
    req.slot = slot;
    queue_.push_back(std::move(req));
}

std::shared_ptr<PlayerModelResult> Dresser::DressModel(const CarCommand& cmd) {
    Request req;
    req.model = cmd.model;
    req.paint = cmd.has_paint ? cmd.paint : -1;
    auto result = std::make_shared<PlayerModelResult>();
    req.result = result;
    queue_.push_back(std::move(req));
    return result;
}

void Dresser::Complete(const Request& req, std::string error) {
    if (req.result && !req.result->done) {
        req.result->error = std::move(error);
        req.result->done = true;
    }
}

void Dresser::Restore(std::shared_ptr<PlayerModelResult> result) {
    for (const Request& req : queue_) Complete(req, "the player car request was cancelled by restore");
    queue_.clear();
    if (!waiting_ && !current_.model.empty() && stage_ != Stage::kSettle && stage_ != Stage::kVerifyModel) {
        Finish(true, "the player car request was cancelled by restore");
    }
    if (!changed_ && stage_ == Stage::kIdle) {
        original_known_ = false;
        if (result) result->done = true;
        return;
    }
    Request req;
    req.restore = true;
    req.result = std::move(result);
    queue_.push_back(std::move(req));
}

std::vector<CarEvent> Dresser::TakeEvents() {
    std::vector<CarEvent> out;
    out.swap(events_);
    return out;
}

void Dresser::Prepare() {
    if (!current_.model.empty()) {
        // Check that the original profile still exists before issuing a stock change.
        stage_ = Stage::kCheckOriginal;
    } else if (target_ == worn_) {
        Finish(false, "the player's car already is garage slot " + std::to_string(target_));
    } else {
        stage_ = Stage::kNum;
    }
}

void Dresser::Next(int64_t now_ms) {
    stage_ = Stage::kIdle;
    current_ = {};
    not_before_ = now_ms;
    while (!queue_.empty()) {
        current_ = std::move(queue_.front());
        queue_.pop_front();
        if (current_.restore) {
            if (changed_ && worn_ != original_) {
                target_ = original_;
                stage_ = Stage::kGetProfile;
                return;
            }
            changed_ = false;
            original_known_ = false;
            Complete(current_);
            current_ = {};
            continue;
        }
        target_ = current_.slot;
        if (original_known_) Prepare();
        else stage_ = Stage::kCurrent;
        return;
    }
}

void Dresser::Finish(bool warning, std::string message) {
    Complete(current_, warning ? message : std::string{});
    if (warning && !changed_) original_known_ = false;
    events_.push_back({warning, std::move(message)});
    stage_ = Stage::kIdle;
    current_ = {};
}

Call Dresser::Poll(int64_t now_ms, uint32_t player_racer, bool free_roam) {
    now_ = now_ms;
    Call c;
    if (waiting_ || !player_racer) return c;
    if (racer_ != 0 && racer_ != player_racer) {
        // A new world owns a new player racer. Never dress it with a slot captured from the old world.
        if (stage_ != Stage::kIdle || changed_) {
            const auto reason = [](const Request& req) {
                return req.restore ? "the previous player car belongs to another world" : "the player racer changed during dressing";
            };
            if (stage_ != Stage::kIdle) Finish(true, reason(current_));
            for (const Request& req : queue_) Complete(req, reason(req));
            queue_.clear();
        }
        original_known_ = false;
        changed_ = false;
    }
    racer_ = player_racer;
    if (stage_ == Stage::kIdle) Next(now_ms);
    if (!current_.model.empty() && current_.result && current_.result->deadline_ms > 0 &&
        now_ms >= current_.result->deadline_ms && stage_ != Stage::kSettle && stage_ != Stage::kVerifyModel) {
        Finish(true, "the live player model request expired before the swap");
        return c;
    }
    if (!free_roam && (!current_.model.empty() || (current_.restore && worn_ == -1))) return c;
    if (now_ms < not_before_) return c;
    if (stage_ == Stage::kSettle) {
        if (!current_.model.empty()) {
            stage_ = Stage::kVerifyModel;
        } else {
            if (current_.restore) original_known_ = false;
            Complete(current_);
            Next(now_ms);
            if (!free_roam && !current_.model.empty()) return c;
        }
    }
    c.racer = player_racer;
    switch (stage_) {
        case Stage::kCurrent: c.native = Native::kCurrentProfile; break;
        case Stage::kNum: c.native = Native::kNumProfiles; break;
        case Stage::kGetProfile:
        case Stage::kCheckOriginal:
            c.native = Native::kGetProfile;
            c.index = stage_ == Stage::kGetProfile ? target_ : original_;
            break;
        case Stage::kChange:
            c.native = Native::kChangeCarByConfig;
            c.ptr = config_;
            break;
        case Stage::kChangeModel:
            c.native = Native::kChangePlayerModel;
            c.text = current_.model;
            c.paint = current_.paint;
            if (c.paint >= 0) c.paint_seed = seed::PaintSeed(c.paint);
            break;
        case Stage::kVerifyModel:
            c.native = Native::kVerifyPlayerModel;
            c.text = current_.model;
            break;
        default: break;
    }
    waiting_ = c.native != Native::kNone;
    return c;
}

void Dresser::Report(const Outcome& o) {
    waiting_ = false;
    if (!o.called) {
        Finish(true, "a native of the player car dressing could not be called");
        return;
    }
    const uint32_t ret = o.ret_written ? o.ret : 0;
    switch (stage_) {
        case Stage::kCurrent:
            if (!o.ret_written || static_cast<int32_t>(ret) < 0) {
                Finish(true, "the player's original garage slot is unavailable");
                break;
            }
            original_ = static_cast<int32_t>(ret);
            worn_ = original_;
            original_known_ = true;
            events_.push_back({false, "the player's car is garage slot " + std::to_string(original_) + " now (it comes back at the end)"});
            Prepare();
            break;
        case Stage::kNum: {
            const int n = static_cast<int32_t>(ret);
            if (target_ < 0 || target_ >= n) {
                Finish(true, "garage slot " + std::to_string(target_) + " does not exist (the save has " + std::to_string(n) + "): the player's car stays");
            } else {
                stage_ = Stage::kGetProfile;
            }
            break;
        }
        case Stage::kCheckOriginal:
            if (ret == 0) Finish(true, "the original garage car is unavailable for restore");
            else stage_ = Stage::kChangeModel;
            break;
        case Stage::kGetProfile:
            config_ = ret;
            if (!config_) {
                Finish(true, "the garage gave no car for slot " + std::to_string(target_) + ": the player's car stays");
            } else {
                stage_ = Stage::kChange;
            }
            break;
        case Stage::kChange:
            worn_ = target_;
            changed_ = !current_.restore;
            events_.push_back({false, (current_.restore ? "the player's own car is back (garage slot " + std::to_string(target_) + ")"
                                                         : "the player's car is now garage slot " + std::to_string(target_)) +
                                          "; its parts finish streaming in a few seconds"});
            stage_ = Stage::kSettle;
            not_before_ = now_ + timing_.dress_settle_ms;
            break;
        case Stage::kChangeModel:
            if (ret != static_cast<uint32_t>(PlayerModelChange::kSubmitted)) {
                Finish(true, ret == static_cast<uint32_t>(PlayerModelChange::kUnknown)
                                 ? "unknown stock vehicle '" + current_.model + "'; use cars.list catalogue=true"
                                 : "the game could not build a stock config for '" + current_.model + "'");
                break;
            }
            worn_ = -1;
            changed_ = true;
            stage_ = Stage::kSettle;
            not_before_ = now_ + timing_.dress_settle_ms;
            verify_deadline_ = now_ + timing_.stream_timeout_ms;
            break;
        case Stage::kVerifyModel:
            if (ret != 0) {
                Finish(false, "the player's stock vehicle is ready: " + current_.model);
            } else if (now_ >= verify_deadline_) {
                Finish(true, "the player's stock vehicle did not finish dressing: " + current_.model);
            } else {
                not_before_ = now_ + timing_.stream_poll_ms;
            }
            break;
        default:
            break;
    }
}

// ================================================================================================================ PathDrive

namespace {

constexpr size_t kBrainMaxDests = 48;       // the brain's array holds 64 (AppendDest does not check: the 65th would be written over its own count)
constexpr double kBrainMinSpacing = 8.0;    // metres between two destinations

std::string Fmt1(const char* format, double a) {
    char buf[200];
    std::snprintf(buf, sizeof(buf), format, a);
    return buf;
}

double HeadingGap(double a, double b) {
    double d = std::fabs(a - b);
    if (d > 180.0) d = 360.0 - d;
    return d;
}

}  // namespace

const char* BrainStateName(int state) {
    switch (state) {
        case 0: return "idle: no throttle, brake held";
        case 1:
        case 2:
        case 3:
        case 5: return "on the lanes";
        case 4: return "no lane to join: it stands, or hops to the lane of its next destination";
        case 6: return "goal reached";
        default: return "unknown";
    }
}

void PathDrive::Event(bool warning, std::string text) {
    events_.push_back({warning, std::move(text)});
}

std::vector<CarEvent> PathDrive::TakeEvents() {
    std::vector<CarEvent> out;
    out.swap(events_);
    return out;
}

bool PathDrive::Start(const CarCommand& cmd, const Route& route, double clock, std::string* why) {
    if (brain_ever_) {
        *why = "car " + cmd.id + " already has a brain from an earlier path: a car takes one brain path (give the next path to a new car)";
        return false;
    }
    PathSampler built;
    if (!built.Build(route, cmd.speed, why)) {
        *why = "route '" + cmd.route + "': " + *why;
        return false;
    }
    const bool replaced = active_;
    id_ = cmd.id;
    route_name_ = cmd.route;
    mode_ = cmd.mode;
    speed_ = cmd.speed;
    sampler_ = std::move(built);
    active_ = true;
    start_clock_ = clock;
    stopping_ = false;
    stop_wanted_ = false;
    stop_tau_ = 0.0;
    placement_required_ = false;
    last_placement_.reset();
    next_log_tau_ = 0.0;
    have_hold_y_ = false;
    stage_ = BStage::kIdle;
    dests_.clear();
    next_dest_ = 0;
    reached_ = false;
    waiting_ = false;
    last_state_ = -1;
    next_brain_log_ = 0.0;
    stats_ = Stats{};
    std::string text = "path " + id_ + (replaced ? " starts again" : " starts") + " (" + (mode_ == PathMode::kBrain ? "brain" : "kinematic") + "): route " + route_name_ +
                       ", " + std::to_string(sampler_.PointCount()) + " points, " + Fmt1("%.1f m", sampler_.Length()) + ", " + Fmt1("%.1f s", sampler_.Duration()) +
                       " at " + DescribeSpeed(speed_) + (speed_.kind == SpeedKind::kMetersPerSecond ? "" : Fmt1(" (%.1f m/s on average)", sampler_.MeanSpeed()));
    if (mode_ == PathMode::kBrain) {
        dests_ = sampler_.Resample(kBrainMaxDests, kBrainMinSpacing);
        stage_ = BStage::kCreate;
        text += "; " + std::to_string(dests_.size()) + " destinations for the game's AI";
    } else {
        text += "; the car is put on the route at every update";
    }
    Event(false, text);
    return true;
}

void PathDrive::Stop(double clock) {
    if (!active_) {
        Event(false, "path " + id_ + ": no path is running, nothing to stop");
        return;
    }
    if (mode_ == PathMode::kKinematic) {
        stop_tau_ = std::max(0.0, clock - start_clock_);
        stopping_ = true;
    } else {
        stop_wanted_ = true;
    }
    Event(false, "path " + id_ + ": stop asked at path time " + Fmt1("%.2f s", std::max(0.0, clock - start_clock_)));
}

void PathDrive::Fail(const std::string& why) {
    Event(true, "path " + id_ + " failed: " + why);
    active_ = false;
    if (mode_ == PathMode::kBrain) stage_ = BStage::kDone;
}

void PathDrive::Summary(const char* why) {
    if (mode_ == PathMode::kKinematic) {
        const double mean = stats_.samples ? stats_.sum_off / static_cast<double>(stats_.samples) : 0.0;
        std::string text = "path " + id_ + " " + why + ": " + std::to_string(stats_.teleports) + " put(s) of the car on the route (" + std::to_string(stats_.refused) +
                           " not made), " + std::to_string(stats_.samples) + " poses compared with the route's place: " + Fmt1("mean off %.2f m", mean) +
                           Fmt1(", max %.2f m", stats_.max_off) + Fmt1(", heading off at most %.1f degrees", stats_.max_heading_off);
        // A car whose matrix could not be read says so here: its poses were not compared (the means above are of the updates that had a fresh one).
        if (stats_.unread > 0) {
            text += "; " + std::to_string(stats_.unread) + " update(s) had no fresh pose to compare (the matrix was unread for up to " + std::to_string(stats_.unread_max) +
                    " updates)";
        }
        Event(false, std::move(text));
    } else {
        std::string seen;
        for (int s = 0; s < 8; ++s) {
            if (stats_.brain_states_seen & (1 << s)) seen += (seen.empty() ? "" : ",") + std::to_string(s);
        }
        Event(false, "path " + id_ + " " + why + ": brain states seen {" + seen + "}, " + std::to_string(stats_.brain_samples) + " reads; farthest along the route " +
                         Fmt1("%.1f", stats_.brain_best_s) + Fmt1(" of %.1f m", sampler_.Length()) + Fmt1(", farthest off the route %.2f m", stats_.brain_max_off));
    }
}

// ---- kinematic

bool PathDrive::PollTeleport(double clock, const CarPose* pose, Teleport* out, uint64_t unread) {
    if (mode_ != PathMode::kKinematic) return false;
    // A take seek may need the terminal sample again. Normal playback releases control after that sample.
    if (!active_ && !(placement_required_ && last_placement_ && last_placement_->last)) return false;
    if (!placement_required_ && last_placement_ && !stopping_ && clock == last_clock_) return false;
    const double tau = clock - start_clock_;
    const PathSample s = stopping_ ? sampler_.AtTime(stop_tau_) : sampler_.AtTime(tau);

    double y = 0.0;
    if (s.has_y) {
        y = s.y;
    } else if (pose) {
        y = pose->position[1];  // the route has no heights: the car keeps the height it has (the ground under it, after a step of physics)
        hold_y_ = y;
        have_hold_y_ = true;
    } else if (have_hold_y_) {
        y = hold_y_;
    } else {
        return false;  // no pose yet: nothing to take the height from
    }

    const bool last = stopping_ || s.finished;
    if (!pose && unread > 0 && last_placement_ && !stopping_) {
        // The matrix cannot be read: there is nothing to compare the route's place with, and the last pose is not where the car is (the car is put on the route
        // all the same: the picture shows it). The progress line says so, so that a run is not read as "the car lags".
        ++stats_.unread;
        stats_.unread_max = std::max(stats_.unread_max, unread);
        if (tau >= next_log_tau_) {
            next_log_tau_ = tau + timing_.path_log_s;
            char buf[240];
            std::snprintf(buf, sizeof(buf), "path %s t=%.2f s=%.1f/%.1f m v=%.1f m/s: route (%.2f, %.2f, %.2f) h %.1f, the car's matrix has not been read for %llu updates: no pose to compare",
                          id_.c_str(), tau, s.s, sampler_.Length(), s.speed, s.x, y, s.z, s.heading, static_cast<unsigned long long>(unread));
            Event(false, buf);
        }
    }
    if (pose && last_placement_ && !stopping_) {
        const double dx = pose->position[0] - s.x;
        const double dz = pose->position[2] - s.z;
        const double off = std::hypot(dx, dz);
        const double hoff = HeadingGap(pose->heading, s.heading);
        stats_.sum_off += off;
        ++stats_.samples;
        stats_.max_off = std::max(stats_.max_off, off);
        stats_.max_heading_off = std::max(stats_.max_heading_off, hoff);
        if (tau >= next_log_tau_) {
            next_log_tau_ = tau + timing_.path_log_s;
            const double fx = std::sin(s.heading * 3.14159265358979323846 / 180.0), fz = std::cos(s.heading * 3.14159265358979323846 / 180.0);
            char buf[420];
            std::snprintf(buf, sizeof(buf),
                          "path %s t=%.2f s=%.1f/%.1f m v=%.1f m/s: route (%.2f, %.2f, %.2f) h %.1f, car (%.2f, %.2f, %.2f) h %.1f, off %.2f m (ahead %+.2f, side %+.2f), %.1f deg",
                          id_.c_str(), tau, s.s, sampler_.Length(), s.speed, s.x, y, s.z, s.heading, pose->position[0], pose->position[1], pose->position[2],
                          pose->heading, off, dx * fx + dz * fz, dx * fz - dz * fx, hoff);
            Event(false, buf);
        }
    }

    out->position[0] = s.x;
    out->position[1] = y;
    out->position[2] = s.z;
    out->heading_native = NativeHeadingDeg(s.heading);
    out->speed = last ? 0.0 : s.speed;
    out->along = s.s;
    out->first = !last_placement_;
    out->last = last;
    pending_placement_ = *out;
    pending_clock_ = clock;
    return true;
}

void PathDrive::ReportTeleport(bool called) {
    if (!called) {
        ++stats_.refused;
        last_placement_.reset();
        Fail("Racer_Teleport could not be called (no guest thread, no such function, or no block for the context): the car stays where it is");
        return;
    }
    ++stats_.teleports;
    last_placement_ = pending_placement_;
    last_clock_ = pending_clock_;
    placement_required_ = false;
    if (active_ && last_placement_->last) {
        active_ = false;
        Summary(stopping_ ? "stopped" : "finished: the car stands at the last point");
    }
}

void PathDrive::RequirePlacement() {
    if (mode_ == PathMode::kKinematic && sampler_.Valid()) placement_required_ = true;
}

bool PathDrive::PlacementReady(double clock) const {
    if (mode_ != PathMode::kKinematic || !sampler_.Valid()) return true;
    if (placement_required_ || !last_placement_) return false;
    return active_ ? !stopping_ && last_clock_ == clock : last_placement_->last;
}

const PathDrive::Teleport* PathDrive::PlacementAt(double clock) const {
    return !placement_required_ && last_placement_ && last_clock_ == clock ? &*last_placement_ : nullptr;
}

// ---- brain

Call PathDrive::PollBrain(int64_t now_ms, uint32_t racer, double y_ref) {
    now_ = now_ms;
    Call c;
    if (!active_ || mode_ != PathMode::kBrain || waiting_ || racer == 0) return c;
    if (stop_wanted_ && stage_ != BStage::kStopping && stage_ != BStage::kDone) {
        if (brain_ != 0 && stage_ >= BStage::kSetSpeed) {
            stage_ = BStage::kStopping;
        } else {
            active_ = false;
            Summary("stopped before the brain was made");
            return c;
        }
    }
    if (now_ms < not_before_) return c;
    c.racer = racer;
    c.brain = brain_;
    switch (stage_) {
        case BStage::kCreate:
            c.native = Native::kCreateBrain;
            y_ref_ = y_ref;
            break;
        case BStage::kSetSpeed:
            c.native = Native::kBrainSetSpeed;
            c.speed = sampler_.MeanSpeed();
            break;
        case BStage::kSetDestSpeed:
            c.native = Native::kBrainSetDestSpeed;
            c.speed = sampler_.MeanSpeed();
            break;
        case BStage::kSetLooping:
            c.native = Native::kBrainSetLooping;
            c.index = 0;  // false: the brain stops at the last destination (HasReachedGoal)
            break;
        case BStage::kAppend: {
            const PathSample& d = dests_[next_dest_];
            c.native = Native::kBrainAppendDest;
            c.position[0] = d.x;
            c.position[1] = d.has_y ? d.y : y_ref_;
            c.position[2] = d.z;
            c.index = static_cast<int32_t>(next_dest_);
            break;
        }
        case BStage::kDrive:
            c.native = Native::kBrainDrive;
            break;
        case BStage::kRunning:
            c.native = Native::kBrainReached;
            break;
        case BStage::kStopping:
            c.native = Native::kBrainStop;
            break;
        case BStage::kIdle:
        case BStage::kDone:
            return c;
    }
    waiting_ = c.native != Native::kNone;
    return c;
}

void PathDrive::ReportBrain(const Outcome& o) {
    waiting_ = false;
    if (!o.called) {
        Fail("a native of the brain program could not be called (no guest thread, no such function, or no block for the context)");
        return;
    }
    const uint32_t ret = o.ret_written ? o.ret : 0;
    const int64_t gap = timing_.brain_gap_ms;
    switch (stage_) {
        case BStage::kCreate:
            brain_ = ret;
            if (!brain_) {
                Fail("BrainFactory_CreateBrainCruising gave no brain");
            } else {
                brain_ever_ = true;
                stage_ = BStage::kSetSpeed;
                not_before_ = now_ + gap;
            }
            break;
        case BStage::kSetSpeed:
            stage_ = BStage::kSetDestSpeed;
            not_before_ = now_ + gap;
            break;
        case BStage::kSetDestSpeed:
            stage_ = BStage::kSetLooping;
            not_before_ = now_ + gap;
            break;
        case BStage::kSetLooping:
            stage_ = dests_.empty() ? BStage::kDrive : BStage::kAppend;
            not_before_ = now_ + gap;
            break;
        case BStage::kAppend:
            if (++next_dest_ >= dests_.size()) stage_ = BStage::kDrive;
            not_before_ = now_ + gap;
            break;
        case BStage::kDrive:
            stage_ = BStage::kRunning;
            not_before_ = now_ + timing_.reached_poll_ms;
            Event(false, "path " + id_ + ": the brain is told to drive (BrainCruising_DriveToNearestRail) with " + std::to_string(dests_.size()) + " destinations");
            break;
        case BStage::kRunning:
            if ((ret & 0xFF) != 0) {
                reached_ = true;
                active_ = false;
                Summary("finished: the brain reports its goal reached");
            } else {
                not_before_ = now_ + timing_.reached_poll_ms;
            }
            break;
        case BStage::kStopping:
            stage_ = BStage::kDone;
            active_ = false;
            Summary("stopped: the brain is back to idle (brake held)");
            break;
        case BStage::kIdle:
        case BStage::kDone:
            break;
    }
}

Call PathDrive::PollBrainDelete(int64_t now_ms, uint32_t racer) {
    now_ = now_ms;
    Call c;
    if (!NeedsBrainDelete() || waiting_ || racer == 0 || now_ms < not_before_) return c;
    c.native = Native::kDeleteBrain;
    c.racer = racer;
    c.brain = brain_;
    waiting_ = true;
    return c;
}

void PathDrive::ReportBrainDelete(const Outcome& o) {
    waiting_ = false;
    if (!o.called) Event(true, "path " + id_ + ": BrainFactory_DeleteBrain could not be called: the brain is left to the car's own delete");
    brain_ = 0;
    brain_gone_ = true;
    not_before_ = now_ + timing_.brain_gap_ms;
}

void PathDrive::NoteBrain(double clock, int state, int dest_index, const CarPose* pose, uint64_t unread) {
    if (!active_ || mode_ != PathMode::kBrain || brain_ == 0 || stage_ < BStage::kRunning) return;
    stats_.brain_states_seen |= 1 << std::clamp(state, 0, 7);
    ++stats_.brain_samples;
    PathSampler::Nearest nearest;
    if (pose) {
        nearest = sampler_.NearestTo(pose->position[0], pose->position[2]);
        stats_.brain_best_s = std::max(stats_.brain_best_s, nearest.s);
        stats_.brain_max_off = std::max(stats_.brain_max_off, nearest.distance);
    }
    const bool changed = state != last_state_;
    if (!changed && clock < next_brain_log_) return;
    next_brain_log_ = clock + timing_.path_log_s;
    std::string text = "path " + id_ + Fmt1(" t=%.2f", clock - start_clock_) + " brain state " + std::to_string(state) + " (" + BrainStateName(state) + ") dest " +
                       std::to_string(dest_index) + "/" + std::to_string(dests_.size());
    if (pose) {
        char buf[200];
        std::snprintf(buf, sizeof(buf), "; car (%.2f, %.2f, %.2f) h %.1f; nearest route point %.1f of %.1f m, %.2f m off", pose->position[0], pose->position[1], pose->position[2],
                      pose->heading, nearest.s, sampler_.Length(), nearest.distance);
        text += buf;
    } else if (unread > 0) {
        text += "; the car's matrix has not been read for " + std::to_string(unread) + " updates: no pose";
    }
    if (changed && last_state_ >= 0) text += "; state was " + std::to_string(last_state_);
    last_state_ = state;
    Event(changed && state == 4, text);
}

// ================================================================================================================ Director

Director::SceneCar* Director::FindLive(const std::string& id) {
    for (auto& c : cars_) {
        if (!c->ended && c->id == id) return c.get();
    }
    return nullptr;
}

void Director::SceneCar::HoldAtSpawn() {
    const CarCommand& spawn = spawner.command();
    hold = CarHoldPose{{spawn.position[0], spawn.position[1], spawn.position[2]}, spawn.heading, spawn.pitch, spawn.roll};
    settling_updates = 0;
    ResetHoldSettlement();
}

void Director::SceneCar::ResetHoldSettlement() {
    hold_clock.reset();
    hold_last_update.reset();
    hold_final_update.reset();
    stable_samples = 0;
}

void Director::BeginScene() {
    scene_on_ = true;
    ambient_calls_ = 0;
    paint_ordinal_ = 0;
    deferred_.clear();
    spawn_failures_.clear();
    place_.clear();
    // A put-back still waiting from the scene before is dropped: this scene places him itself, and its own end puts him back to where he stood BEFORE the first scene (the origin is kept).
    restore_ = false;
    restore_since_ms_ = -1;
    place_check_ = false;
    if (!registry_.Find("player")) registry_.Add("player", true);
}

bool Director::IsDeferred(const std::string& id) const {
    for (const Deferred& d : deferred_) {
        if (d.cmd.id == id) return true;
    }
    return false;
}

Director::Applied Director::StartCar(const CarCommand& cmd) {
    Applied a;
    if (cmd.verb == CarVerb::kAmbient) {
        auto entry = std::make_unique<AmbientEntry>(timing_);
        entry->id = cmd.id;
        entry->car.Start(cmd);
        ambient_.push_back(std::move(entry));
        if (!registry_.Find(cmd.id)) registry_.Add(cmd.id, false);
        a.message = "placing " + DescribeCarCommand(cmd) + " (an ambient car: the game's parked spawner makes it from the layout item)";
        return a;
    }
    auto car = std::make_unique<SceneCar>(timing_);
    car->id = cmd.id;
    car->spawner.Start(cmd);
    if (cmd.hold) car->HoldAtSpawn();
    cars_.push_back(std::move(car));
    if (!registry_.Find(cmd.id)) registry_.Add(cmd.id, false);
    a.message = "spawning " + DescribeCarCommand(cmd);
    return a;
}

// A car that takes a paint and was not given one gets the default of its place in the scene (scene_seed.h): never the game's random pick.
static CarCommand WithPaint(const CarCommand& in, int* ordinal) {
    CarCommand cmd = in;
    const bool takes_paint = cmd.verb == CarVerb::kAmbient || (cmd.verb == CarVerb::kSpawn && cmd.source == CarSource::kModel);
    if (!takes_paint) return cmd;
    if (!cmd.has_paint) {
        cmd.has_paint = true;
        cmd.paint = seed::DefaultPaint(*ordinal);
        cmd.paint_default = true;
    }
    ++*ordinal;
    return cmd;
}

Director::Applied Director::Apply(const CarCommand& in_cmd, double clock, const Route* route) {
    Applied a;
    const CarCommand cmd = WithPaint(in_cmd, &paint_ordinal_);
    switch (cmd.verb) {
        case CarVerb::kAmbient:
        case CarVerb::kSpawn: {
            if (FindLive(cmd.id) || FindLiveAmbient(cmd.id) || IsDeferred(cmd.id)) {
                a.ok = false;
                a.message = "car " + cmd.id + " already exists: a second " + (cmd.verb == CarVerb::kAmbient ? "ambient" : "spawn") + " of it is ignored";
                return a;
            }
            spawn_failures_.erase(cmd.id);
            if (cmd.relative) {
                // The place is in another car's frame: it is worked out when that car has a pose worth taking (ResolveDeferred, from Poll). The id is known at once (the camera may name it).
                if (!registry_.Find(cmd.anchor)) {
                    a.ok = false;
                    a.message = "car " + cmd.id + " near " + cmd.anchor + ": there is no car " + cmd.anchor + " (never spawned, or already deleted): not placed";
                    spawn_failures_[cmd.id] = a.message;
                    return a;
                }
                Deferred d;
                d.cmd = cmd;
                deferred_.push_back(std::move(d));
                registry_.Add(cmd.id, false);
                a.message = std::string(cmd.verb == CarVerb::kAmbient ? "placing " : "spawning ") + DescribeCarCommand(cmd) + " (when " + cmd.anchor + "'s pose is known)";
                return a;
            }
            return StartCar(cmd);
        }
        case CarVerb::kPlace: {
            spawn_failures_.erase("player");
            place_.push_back(cmd);
            a.message = "the player's car is to be put at " + DescribeCarCommand(cmd).substr(cmd.id.size() + 4);
            return a;
        }
        case CarVerb::kDelete: {
            spawn_failures_.erase(cmd.id);
            for (auto it = deferred_.begin(); it != deferred_.end(); ++it) {
                if (it->cmd.id != cmd.id) continue;
                deferred_.erase(it);
                registry_.Remove(cmd.id);
                a.message = "car " + cmd.id + " was still waiting for the car it is near: dropped before it was placed";
                return a;
            }
            if (AmbientEntry* amb = FindLiveAmbient(cmd.id)) {
                const bool placed = amb->car.Placed() || amb->car.stage() == AmbientCar::Stage::kRemove;
                amb->ended = true;
                amb->car.RequestDelete();
                registry_.Remove(cmd.id);
                a.message = "removing ambient car " + cmd.id + (placed ? " (AmbientMgr_RemoveAmbientFromLayout)" : " (it was not placed yet: dropped)");
                return a;
            }
            SceneCar* car = FindLive(cmd.id);
            if (!car) {
                a.ok = false;
                a.message = "car " + cmd.id + " does not exist (never spawned, or already deleted): nothing to delete";
                return a;
            }
            car->ended = true;
            car->spawner.RequestDelete();
            registry_.Remove(cmd.id);
            a.message = "deleting car " + cmd.id + (car->spawner.Ready() ? "" : " (when its spawn has run to the end)");
            return a;
        }
        case CarVerb::kProfile:
            dresser_.Dress(cmd.slot);
            a.message = "the player's car to garage slot " + std::to_string(cmd.slot);
            return a;
        case CarVerb::kPlayerModel:
            a.model_result = dresser_.DressModel(cmd);
            a.message = "the player's car to stock " + cmd.model;
            return a;
        case CarVerb::kHold:
        case CarVerb::kRelease: {
            SceneCar* car = FindLive(cmd.id);
            if (!car) return {false, "car " + cmd.id + " must be a spawned scene car to hold or release it"};
            if (cmd.verb == CarVerb::kRelease) {
                car->hold.reset();
            } else {
                if (!car->spawner.command().anchor.empty()) return {false, "car " + cmd.id + " needs an absolute spawn position to hold it"};
                if (car->path.BrainStarted() || (car->path.Active() && car->path.mode() == PathMode::kBrain)) {
                    return {false, "car " + cmd.id + " is assigned to a brain path"};
                }
                car->path = PathDrive(timing_);
                if (!car->hold) car->HoldAtSpawn();
            }
            return {true, DescribeCarCommand(cmd)};
        }
        case CarVerb::kPath: {
            if (IsDeferred(cmd.id)) {
                a.ok = false;
                a.message = "car " + cmd.id + " is still waiting for the car it is near: it has no route to drive yet (put the path after the car is on the road)";
                return a;
            }
            if (FindLiveAmbient(cmd.id)) {
                a.ok = false;
                a.message = "car " + cmd.id + " is an ambient car: it stands where it was placed and takes no route (spawn a car for a path)";
                return a;
            }
            SceneCar* car = FindLive(cmd.id);
            if (!car) {
                a.ok = false;
                a.message = "car " + cmd.id + " does not exist (never spawned, or already deleted): no path for it";
                return a;
            }
            if (!route) {
                a.ok = false;
                a.message = "car " + cmd.id + " path " + cmd.route + ": the route file was not read";
                return a;
            }
            std::string why;
            if (!car->path.Start(cmd, *route, clock, &why)) {
                a.ok = false;
                a.message = "car " + cmd.id + " path " + cmd.route + ": " + why;
                return a;
            }
            car->hold.reset();
            a.message = DescribeCarCommand(cmd) + (car->spawner.Ready() ? "" : " (when the car is ready)");
            return a;
        }
        case CarVerb::kStop: {
            if (IsDeferred(cmd.id)) {
                a.ok = false;
                a.message = "car " + cmd.id + " is still waiting for the car it is near: nothing to stop";
                return a;
            }
            if (FindLiveAmbient(cmd.id)) {
                a.ok = false;
                a.message = "car " + cmd.id + " is an ambient car: it has no route to stop (it stands where it was placed)";
                return a;
            }
            SceneCar* car = FindLive(cmd.id);
            if (!car) {
                a.ok = false;
                a.message = "car " + cmd.id + " does not exist (never spawned, or already deleted): nothing to stop";
                return a;
            }
            if (!car->path.Active()) {
                a.ok = false;
                a.message = "car " + cmd.id + " has no path running (it never had one, or it is over): nothing to stop";
                return a;
            }
            car->path.Stop(clock);
            a.message = "stopping car " + cmd.id;
            return a;
        }
    }
    return a;
}

void Director::EndScene() {
    spawn_failures_.clear();
    if (!scene_on_ && cars_.empty() && ambient_.empty() && !dresser_.Busy() && !dresser_.Changed()) return;
    int n = 0;
    for (auto& c : cars_) {
        if (c->ended) continue;
        c->ended = true;
        c->spawner.RequestDelete();
        registry_.Remove(c->id);
        ++n;
    }
    for (auto& a : ambient_) {
        if (a->ended) continue;
        a->ended = true;
        a->car.RequestDelete();
        registry_.Remove(a->id);
        ++n;
    }
    for (const Deferred& d : deferred_) {
        registry_.Remove(d.cmd.id);
        ++n;
    }
    deferred_.clear();
    place_.clear();  // a `car player at` that has not made its call is dropped
    // The player's car goes back to where he stood before the scene's first place, when that is safe (PollPlayer says whether it is): only if the scene moved him.
    restore_ = have_origin_ && (placed_ || place_pending_ == PlaceKind::kPlace);
    restore_since_ms_ = -1;
    if (!restore_) registry_.Remove("player");  // (kept while he is to be put back: the put-back reads where he stands)
    dresser_.Restore();
    scene_on_ = false;
    const bool restore = dresser_.Changed() || dresser_.Busy();
    if (n > 0 || restore || restore_) {
        events_.push_back({false, "the scene is over: " + std::to_string(n) + " car(s) to delete" + (restore ? ", the player's car to restore" : "") +
                                      (restore_ ? ", the player's car to put back" : "")});
    }
}

void Director::Collect(SceneCar& car) {
    Spawner& sp = car.spawner;
    if (sp.Ready() && !car.was_ready) {
        car.was_ready = true;
        ++spawned_;
        events_.push_back({false, "car " + car.id + " is ready"});
    }
}

Director::Next Director::Poll(int64_t now_ms, uint32_t player_racer, bool allow_calls, bool free_roam) {
    Next out;
    if (pending_car_ || pending_dresser_ || pending_path_car_ || pending_ambient_ || place_pending_ != PlaceKind::kNone) return out;  // a call is in flight: its Report comes first

    // Finished spawns leave: the log lines first, then the registry.
    for (auto it = cars_.begin(); it != cars_.end();) {
        SceneCar& car = **it;
        for (CarEvent& e : car.path.TakeEvents()) events_.push_back(std::move(e));
        if (car.spawner.Finished()) {
            if (!car.spawner.ok()) {
                ++failed_;
                events_.push_back({true, "car " + car.id + " failed: " + car.spawner.failure()});
                if (!car.ended) {
                    spawn_failures_[car.id] = "car " + car.id + " failed to spawn: " + car.spawner.failure();
                }
            } else if (car.was_ready) {
                ++deleted_;
                events_.push_back({false, "car " + car.id + " is deleted"});
            } else {
                events_.push_back({false, "car " + car.id + " was dropped before it was made"});
            }
            if (!car.ended) registry_.Remove(car.id);
            it = cars_.erase(it);
        } else {
            ++it;
        }
    }
    // Finished ambient cars leave the same way. (A failure was logged by the machine as it happened.)
    for (auto it = ambient_.begin(); it != ambient_.end();) {
        AmbientEntry& a = **it;
        for (CarEvent& e : a.car.TakeEvents()) events_.push_back(std::move(e));
        if (a.car.Finished()) {
            if (!a.car.ok()) {
                ++failed_;
                if (!a.ended) spawn_failures_[a.id] = "car " + a.id + " failed to spawn: " + a.car.failure();
            } else if (a.was_placed) {
                ++deleted_;
                events_.push_back({false, "car " + a.id + " (ambient) is removed: layout item " + std::to_string(a.car.layout_id()) + " given back"});
            } else {
                events_.push_back({false, "car " + a.id + " (ambient) was dropped before it was placed"});
            }
            if (!a.ended) registry_.Remove(a.id);
            it = ambient_.erase(it);
        } else {
            ++it;
        }
    }
    for (CarEvent& e : dresser_.TakeEvents()) events_.push_back(std::move(e));
    NotePlacedPose();
    if (!allow_calls) return out;
    ResolveDeferred(now_ms);

    auto take = [&](SceneCar& car) {
        Call c = car.spawner.Poll(now_ms);
        if (c.native == Native::kNone) return false;
        out.car = car.id;
        out.call = std::move(c);
        pending_car_ = &car;
        return true;
    };
    // Deletes first (a finished take should not wait behind a spawn), then the player's car, then the spawns in the order of the file.
    for (auto& c : cars_) {
        if (!c->spawner.delete_requested()) continue;
        if (c->spawner.Ready() && c->path.NeedsBrainDelete()) {
            // the brain goes before the opponent does; the delete waits for it
            Call bc = c->path.PollBrainDelete(now_ms, c->spawner.racer());
            if (bc.native != Native::kNone) {
                out.car = c->id;
                out.call = std::move(bc);
                pending_path_car_ = c.get();
                pending_path_delete_ = true;
                return out;
            }
            continue;
        }
        if (take(*c)) return out;
    }
    auto take_ambient = [&](AmbientEntry& a) {
        Call c = a.car.Poll(now_ms, gate_);
        if (c.native == Native::kNone) return false;
        out.car = a.id;
        out.call = std::move(c);
        pending_ambient_ = &a;
        if (out.call.native == Native::kAddAmbient) ++ambient_calls_;
        return true;
    };
    gate_.placed_so_far = ambient_calls_;
    for (auto& a : ambient_) {
        if (a->car.delete_requested() && take_ambient(*a)) return out;
    }
    {
        Call c = dresser_.Poll(now_ms, player_racer, free_roam);
        if (c.native != Native::kNone) {
            out.car = "player";
            out.call = std::move(c);
            pending_dresser_ = true;
            return out;
        }
    }
    {
        Call c = PollPlayer(now_ms, player_racer);
        if (c.native != Native::kNone) {
            out.car = "player";
            out.call = std::move(c);
            return out;
        }
    }
    for (auto& c : cars_) {
        if (c->spawner.delete_requested()) continue;
        if (take(*c)) return out;
        if (c->ended || !c->spawner.Ready() || !c->path.Active() || c->path.mode() != PathMode::kBrain) continue;
        const CarEntry* e = registry_.Find(c->id);
        Call bc = c->path.PollBrain(now_ms, c->spawner.racer(), e && e->have_pose ? e->pose.position[1] : 0.0);
        if (bc.native != Native::kNone) {
            out.car = c->id;
            out.call = std::move(bc);
            pending_path_car_ = c.get();
            pending_path_delete_ = false;
            return out;
        }
    }
    for (auto& a : ambient_) {
        if (!a->car.delete_requested() && take_ambient(*a)) return out;
    }
    return out;
}

void Director::Report(const Outcome& outcome) {
    if (place_pending_ != PlaceKind::kNone) {
        ReportPlayer(outcome);
    } else if (pending_dresser_) {
        dresser_.Report(outcome);
    } else if (pending_path_car_) {
        if (pending_path_delete_) pending_path_car_->path.ReportBrainDelete(outcome);
        else pending_path_car_->path.ReportBrain(outcome);
    } else if (pending_car_) {
        pending_car_->spawner.Report(outcome);
        Collect(*pending_car_);
    } else if (pending_ambient_) {
        AmbientEntry& ambient = *pending_ambient_;
        ambient.car.Report(outcome);
        if (ambient.car.EverPlaced() && !ambient.was_placed) {
            ambient.was_placed = true;
            ++spawned_;
        }
    }
    pending_car_ = nullptr;
    pending_ambient_ = nullptr;
    pending_path_car_ = nullptr;
    pending_path_delete_ = false;
    pending_dresser_ = false;
}

void Director::CancelPending() {
    if (place_pending_ == PlaceKind::kPlace) {
        spawn_failures_["player"] = "the player's placement was cancelled";
    }
    place_pending_ = PlaceKind::kNone;
    pending_car_ = nullptr;
    pending_ambient_ = nullptr;
    pending_path_car_ = nullptr;
    pending_path_delete_ = false;
    pending_dresser_ = false;
}

void Director::MarkLost(uint32_t racer) {
    for (auto& c : cars_) {
        if (c->spawner.racer() == racer && !c->spawner.Finished()) c->spawner.MarkLost();
    }
}

// ---- a car near another

// The pose of the car `id` for a `near` car. A scene car must be ready (its spawn ran to its end) and have a pose, an ambient car placed and have one, the player's car must not have a
// placement of the scene still to make or to be read; a car that is itself waiting for the car it is near is waited for. No such car (never made, deleted, failed) is kGone.
Director::Anchor Director::ResolveAnchor(const std::string& id, CarPose* pose, std::string* why) {
    const CarEntry* e = registry_.Find(id);
    if (id == "player") {
        if (!place_.empty() || place_pending_ == PlaceKind::kPlace) {
            *why = "the player's car, which the scene is still putting at its place";
            return Anchor::kWait;
        }
        if (!e || !e->have_pose) {
            *why = "the player's car, whose pose is not known yet";
            return Anchor::kWait;
        }
        if (place_check_ && e->pose_updates <= place_reads_) {
            *why = "the player's car, whose pose has not been read since it was put at its place";
            return Anchor::kWait;
        }
        *pose = e->pose;
        return Anchor::kReady;
    }
    if (IsDeferred(id)) {
        *why = "car " + id + ", which is itself waiting for the car it is near";
        return Anchor::kWait;
    }
    if (const SceneCar* c = FindLive(id)) {
        if (c->spawner.Finished()) return Anchor::kGone;
        if (!c->spawner.Ready()) {
            *why = "car " + id + " to be ready (its spawn is at '" + c->spawner.StageName() + "')";
            return Anchor::kWait;
        }
        if (!e || !e->have_pose) {
            *why = "car " + id + ", whose pose is not known yet";
            return Anchor::kWait;
        }
        *pose = e->pose;
        return Anchor::kReady;
    }
    if (const AmbientEntry* a = FindLiveAmbient(id)) {
        if (a->car.Finished()) return Anchor::kGone;
        if (!a->car.Placed() || !e || !e->have_pose) {
            *why = "car " + id + " (ambient) to stand in the world";
            return Anchor::kWait;
        }
        *pose = e->pose;
        return Anchor::kReady;
    }
    return Anchor::kGone;
}

void Director::ResolveDeferred(int64_t now_ms) {
    for (size_t k = 0; k < deferred_.size();) {
        Deferred& d = deferred_[k];
        if (d.first_ms < 0) d.first_ms = now_ms;
        CarPose pose;
        std::string why;
        const Anchor state = ResolveAnchor(d.cmd.anchor, &pose, &why);
        if (state == Anchor::kGone || (state == Anchor::kWait && now_ms - d.first_ms > kNearGiveUpMs)) {
            ++failed_;
            events_.push_back({true, state == Anchor::kGone ? "car " + d.cmd.id + " is not placed: car " + d.cmd.anchor + ", which it is near, is gone (deleted, failed, or never made)"
                                                          : "car " + d.cmd.id + " is not placed: it waited " + std::to_string(kNearGiveUpMs / 1000) + " s for " + why});
            spawn_failures_[d.cmd.id] = events_.back().text;
            registry_.Remove(d.cmd.id);
            deferred_.erase(deferred_.begin() + static_cast<std::ptrdiff_t>(k));
            continue;
        }
        if (state == Anchor::kWait) {
            if (why != d.waiting_for) {
                d.waiting_for = why;
                events_.push_back({false, "car " + d.cmd.id + " (near " + d.cmd.anchor + ") waits for " + why});
            }
            ++k;
            continue;
        }
        CarCommand cmd = d.cmd;
        ResolveRelative(pose, cmd, cmd.position, &cmd.heading);
        cmd.has_heading = true;
        cmd.relative = false;
        char buf[400];
        std::snprintf(buf, sizeof(buf),
                      "car %s near %s: %s is at (%.2f, %.2f, %.2f) heading %.1f; %.2f right, %.2f up, %.2f ahead of it (and %.1f degrees round) is (%.2f, %.2f, %.2f) heading %.1f",
                      cmd.id.c_str(), cmd.anchor.c_str(), cmd.anchor.c_str(), pose.position[0], pose.position[1], pose.position[2], pose.heading, cmd.offset[0], cmd.offset[1],
                      cmd.offset[2], d.cmd.has_heading ? d.cmd.heading : 0.0, cmd.position[0], cmd.position[1], cmd.position[2], cmd.heading);
        events_.push_back({false, buf});
        deferred_.erase(deferred_.begin() + static_cast<std::ptrdiff_t>(k));
        const Applied started = StartCar(cmd);
        events_.push_back({!started.ok, started.message});
    }
}

// ---- the player's car

Call Director::PollPlayer(int64_t now_ms, uint32_t player_racer) {
    Call none;
    if (!player_racer || dresser_.Busy()) return none;  // (the dressing changes the car under him: the place waits for it to settle)
    const CarEntry* pe = registry_.Find("player");
    const bool have_pose = pe && pe->have_pose;
    if (!place_.empty()) {
        CarCommand cmd = place_.front();
        place_.pop_front();
        if (!cmd.has_heading && !have_pose) {
            events_.push_back({true, "the player's car is not put at " + DescribeCarCommand(cmd).substr(cmd.id.size() + 4) + ": the line gave no heading and his pose cannot be read to keep it"});
            spawn_failures_["player"] = events_.back().text;
            return none;
        }
        if (!have_origin_ && !placed_) {
            if (have_pose) {
                for (int k = 0; k < 3; ++k) origin_position_[k] = pe->pose.position[k];
                origin_heading_ = pe->pose.heading;
                have_origin_ = true;
            } else {
                events_.push_back({true, "the player's pose is not known: he cannot be put back where he stood at the scene's end"});
            }
        }
        place_asked_ = cmd;
        place_asked_.heading = cmd.has_heading ? cmd.heading : pe->pose.heading;
        place_asked_.has_heading = true;
        placed_racer_ = player_racer;
        Call c;
        c.native = Native::kTeleport;
        c.racer = player_racer;
        c.on_player = true;
        for (int k = 0; k < 3; ++k) c.position[k] = cmd.position[k];
        c.heading_native = NativeHeadingDeg(place_asked_.heading);
        c.speed = 0.0;
        place_pending_ = PlaceKind::kPlace;
        return c;
    }
    if (!restore_) return none;

    if (restore_since_ms_ < 0) restore_since_ms_ = now_ms;
    auto abandon = [&](const std::string& why) {
        events_.push_back({false, "the player's car is not put back: " + why});
        restore_ = false;
        have_origin_ = false;
        placed_ = false;
        place_check_ = false;
        if (!scene_on_) registry_.Remove("player");
    };
    if (!have_origin_ || !placed_) {
        abandon("the scene never put him anywhere");
        return none;
    }
    if (player_racer != placed_racer_) {
        abandon("his car is not the one the scene placed (the world was rebuilt, or the car was changed)");
        return none;
    }
    if (!have_pose) {
        if (now_ms - restore_since_ms_ > kRestoreGiveUpMs) abandon("his pose could not be read");
        return none;
    }
    const double dx = pe->pose.position[0] - placed_position_[0];
    const double dz = pe->pose.position[2] - placed_position_[2];
    const double drift = std::sqrt(dx * dx + dz * dz);
    if (drift > kRestoreMaxDriftM) {
        char buf[200];
        std::snprintf(buf, sizeof(buf), "he is %.1f m from where the scene left him (more than %.0f m): somebody drove him, and he is not fetched back", drift, kRestoreMaxDriftM);
        abandon(buf);
        return none;
    }
    place_asked_ = CarCommand{};
    place_asked_.id = "player";
    place_asked_.verb = CarVerb::kPlace;
    for (int k = 0; k < 3; ++k) place_asked_.position[k] = origin_position_[k];
    place_asked_.heading = origin_heading_;
    place_asked_.has_heading = true;
    Call c;
    c.native = Native::kTeleport;
    c.racer = player_racer;
    c.on_player = true;
    for (int k = 0; k < 3; ++k) c.position[k] = origin_position_[k];
    c.heading_native = NativeHeadingDeg(origin_heading_);
    c.speed = 0.0;
    place_pending_ = PlaceKind::kRestore;
    return c;
}

void Director::ReportPlayer(const Outcome& o) {
    const PlaceKind kind = place_pending_;
    place_pending_ = PlaceKind::kNone;
    const CarEntry* pe = registry_.Find("player");
    if (!o.called) {
        if (kind == PlaceKind::kRestore) {
            events_.push_back({true, "the player's car could not be put back (Racer_Teleport was not called): he stays where the scene left him"});
            restore_ = false;
            have_origin_ = false;
            placed_ = false;
            if (!scene_on_) registry_.Remove("player");
        } else {
            events_.push_back({true, "the player's car could not be put at its place (Racer_Teleport was not called): he stays where he is"});
            spawn_failures_["player"] = events_.back().text;
            if (!placed_) have_origin_ = false;
        }
        return;
    }
    place_check_ = true;
    place_check_polls_ = 0;
    place_reads_ = pe ? pe->pose_updates : 0;
    if (kind == PlaceKind::kPlace) {
        spawn_failures_.erase("player");
        placed_ = true;
        for (int k = 0; k < 3; ++k) placed_position_[k] = place_asked_.position[k];
    } else {
        events_.push_back({false, "the player's car is put back where he stood before the scene"});
        restore_ = false;
        have_origin_ = false;
        placed_ = false;
        drop_player_after_check_ = !scene_on_;  // his registry entry goes once the pose after the put-back is logged
    }
}

void Director::NotePlacedPose() {
    if (!place_check_) return;
    const CarEntry* pe = registry_.Find("player");
    if (!pe || ++place_check_polls_ > kPlaceCheckPolls) {  // no entry any more, or the pose has not been read in all this time: no line
        place_check_ = false;
        place_check_polls_ = 0;
        if (drop_player_after_check_) registry_.Remove("player");
        drop_player_after_check_ = false;
        return;
    }
    if (!pe->have_pose || pe->pose_updates <= place_reads_) return;
    place_check_ = false;
    place_check_polls_ = 0;
    const CarPose& p = pe->pose;
    const double dx = p.position[0] - place_asked_.position[0];
    const double dz = p.position[2] - place_asked_.position[2];
    double dh = std::fabs(p.heading - place_asked_.heading);
    if (dh > 180.0) dh = 360.0 - dh;
    char buf[400];
    std::snprintf(buf, sizeof(buf),
                  "the player's car stands at (%.2f, %.2f, %.2f) heading %.1f: the call asked for (%.2f, %.2f, %.2f) heading %.1f (%.2f m off on the ground, %.2f m in height: he settles on "
                  "the road after it, %.1f degrees)",
                  p.position[0], p.position[1], p.position[2], p.heading, place_asked_.position[0], place_asked_.position[1], place_asked_.position[2], place_asked_.heading,
                  std::sqrt(dx * dx + dz * dz), p.position[1] - place_asked_.position[1], dh);
    events_.push_back({false, buf});
    if (drop_player_after_check_) registry_.Remove("player");
    drop_player_after_check_ = false;
}

namespace {

// How many updates the pose of `e` has gone unread at update `frame` (0: fresh, or the caller does not count updates, or it never had one).
uint64_t UnreadUpdates(const CarEntry* e, uint64_t frame) {
    if (!e || !e->have_pose || frame == kNoFrame || frame <= e->pose_frame) return 0;
    const uint64_t age = frame - e->pose_frame;
    return age > kPoseFreshUpdates ? age : 0;
}

}  // namespace

void Director::PollTeleports(double clock, std::vector<TeleportDue>* out, uint64_t frame) {
    for (auto& c : cars_) {
        if (c->ended) continue;
        TeleportDue due;
        if (c->hold) {
            if (!c->spawner.InWorld()) continue;
            due.hold = c->hold;
            due.hold_activated = c->spawner.HasEntity() && c->spawner.stage() != Spawner::Stage::kActivate;
        } else {
            if (!c->spawner.Ready()) continue;
            const CarEntry* e = registry_.Find(c->id);
            const uint64_t unread = UnreadUpdates(e, frame);
            const CarPose* pose = e && e->have_pose && unread == 0 ? &e->pose : nullptr;
            if (!c->path.PollTeleport(clock, pose, &due.teleport, unread)) continue;
        }
        due.car = c->id;
        due.racer = c->spawner.racer();
        out->push_back(std::move(due));
    }
}

void Director::ReportTeleport(const std::string& car, bool called) {
    for (auto& c : cars_) {
        if (c->id == car && !c->ended) {
            c->path.ReportTeleport(called);
            return;
        }
    }
}

bool Director::ReportHoldPlacement(const std::string& car, double clock, uint64_t update, bool called, const CarSuspension& suspension) {
    SceneCar* c = FindLive(car);
    if (!c || !c->hold) return false;
    const bool consecutive = c->hold_last_update && update == *c->hold_last_update + 1;
    if (!called || !consecutive) c->ResetHoldSettlement();
    if (!called) return false;
    c->hold_last_update = update;
    c->hold_clock = clock;

    if (!c->hold_final_update) {
        constexpr unsigned kStableSuspensionSamples = 12;
        constexpr double kSuspensionToleranceM = 0.00015;
        const auto& heights = suspension.wheel_y;
        const auto readable = std::count_if(heights.begin(), heights.end(), [](const auto& height) {
            return height && std::isfinite(*height);
        });
        if (!consecutive || !suspension.contacts || !suspension.wheel_count || readable != suspension.wheel_count) {
            c->stable_samples = 0;
            return false;
        }
        // While a take holds scene time the physics step can be as short as 0.1 ms.
        // Allow progress for up to 0.6 seconds at that step, then let a stalled hold time out.
        constexpr unsigned kMaxSettlingUpdates = 6000;
        if (c->settling_updates < kMaxSettlingUpdates) {
            ++c->settling_updates;
            ++suspension_progress_;
        }
        bool stable = c->stable_samples > 0 && suspension.contacts == c->suspension_anchor.contacts;
        for (size_t i = 0; stable && i < heights.size(); ++i) {
            const auto& anchor = c->suspension_anchor.wheel_y[i];
            stable = heights[i].has_value() == anchor.has_value() &&
                     (!heights[i] || std::fabs(*heights[i] - *anchor) <= kSuspensionToleranceM);
        }
        if (!stable) {
            c->suspension_anchor = suspension;
            c->stable_samples = 0;
        }
        if (++c->stable_samples == kStableSuspensionSamples) {
            c->hold_final_update = update;
            events_.push_back({false, "car " + car + " hold finalized at update " + std::to_string(update)});
        }
    }
    return c->hold_final_update.has_value();
}

void Director::RequirePlacements() {
    for (const auto& c : cars_) {
        if (c->ended) continue;
        c->path.RequirePlacement();
        c->hold_clock.reset();
    }
}

bool Director::PlayerPlacementSettled(std::string* waiting_for) const {
    std::string why;
    if (const auto failed = spawn_failures_.find("player"); failed != spawn_failures_.end()) why = failed->second;
    else if (dresser_.Busy()) why = "the player's car is still being dressed";
    else if (!place_.empty() || place_pending_ != PlaceKind::kNone) why = "the player's car is still being placed";
    if (why.empty()) return true;
    if (waiting_for) *waiting_for = why;
    return false;
}

bool Director::CarsSettled(std::optional<double> take_clock, std::string* waiting_for) const {
    const auto wait = [&](const std::string& why) {
        if (waiting_for) *waiting_for = why;
        return false;
    };
    const auto have_pose = [&](const std::string& id) {
        const CarEntry* entry = registry_.Find(id);
        return entry && entry->have_pose;
    };
    if (!spawn_failures_.empty()) return wait(spawn_failures_.begin()->second);
    if (!PlayerPlacementSettled(waiting_for)) return false;
    for (const auto& c : cars_) {
        if (c->ended) continue;
        if (!c->spawner.ok()) return wait("car " + c->id + " failed to spawn: " + c->spawner.failure());
        if (!c->spawner.Ready()) return wait("car " + c->id + " has not had its final placement");
        if (c->hold && (!c->hold_clock || (take_clock && c->hold_clock != take_clock))) {
            return wait("car " + c->id + " has not had its hold placement for the current scene time");
        }
        if (c->hold && !c->hold_final_update) return wait("car " + c->id + " is settling its held suspension");
        if (take_clock && !c->path.PlacementReady(*take_clock)) return wait("car " + c->id + " has not had its route placement for the current scene time");
        if (!have_pose(c->id)) return wait("car " + c->id + " is not ready (its pose is not readable yet)");
    }
    for (const auto& a : ambient_) {
        if (a->ended) continue;
        if (!a->car.ok()) return wait("car " + a->id + " failed to spawn: " + a->car.failure());
        if (!a->car.Placed() || !have_pose(a->id)) return wait("ambient car " + a->id + " has not appeared at its placement");
    }
    if (!deferred_.empty()) return wait("car " + deferred_.front().cmd.id + " is waiting for its relative spawn placement");
    return true;
}

Director::Placement Director::PlacementOf(const std::string& id, double clock) {
    Placement result;
    if (const SceneCar* c = FindLive(id)) {
        result.spawn_complete = c->spawner.Ready();
        if (c->spawner.HasEntity() || (c->hold && c->spawner.InWorld())) result.racer = c->spawner.racer();
        result.route_placement = c->path.PlacementAt(clock);
        result.route_controlled = c->path.Active() || result.route_placement != nullptr;
        if (c->hold) {
            result.hold = &*c->hold;
            result.hold_final_update = c->hold_final_update;
        }
    } else if (const AmbientEntry* a = FindLiveAmbient(id); a && a->car.Placed()) {
        result.spawn_complete = true;
        result.layout_id = a->car.layout_id();
    }
    return result;
}

std::vector<Director::BrainReader> Director::BrainReaders() const {
    std::vector<BrainReader> out;
    for (const auto& c : cars_) {
        if (!c->ended && c->spawner.Ready() && c->path.Active() && c->path.BrainRunning()) out.push_back({c->id, c->path.brain()});
    }
    return out;
}

void Director::NoteBrain(const std::string& id, double clock, int state, int dest_index, uint64_t frame) {
    for (auto& c : cars_) {
        if (c->id != id || c->ended) continue;
        const CarEntry* e = registry_.Find(id);
        const uint64_t unread = UnreadUpdates(e, frame);
        c->path.NoteBrain(clock, state, dest_index, e && e->have_pose && unread == 0 ? &e->pose : nullptr, unread);
        return;
    }
}

const PathDrive* Director::PathOf(const std::string& id) const {
    for (const auto& c : cars_) {
        if (!c->ended && c->id == id) return &c->path;
    }
    return nullptr;
}

std::vector<Director::Reader> Director::PoseReaders() const {
    std::vector<Reader> out;
    for (const auto& c : cars_) {
        if (!c->ended && c->spawner.HasEntity()) out.push_back({c->id, c->spawner.racer()});
    }
    return out;
}

std::vector<Director::Reader> Director::InWorld() const {
    std::vector<Reader> out;
    for (const auto& c : cars_) {
        if (c->spawner.InWorld()) out.push_back({c->id, c->spawner.racer()});
    }
    return out;
}

std::vector<CarEvent> Director::TakeEvents() {
    for (auto& c : cars_) {
        for (CarEvent& e : c->path.TakeEvents()) events_.push_back(std::move(e));
    }
    for (auto& a : ambient_) {
        for (CarEvent& e : a->car.TakeEvents()) events_.push_back(std::move(e));
    }
    std::vector<CarEvent> out;
    out.swap(events_);
    return out;
}

}  // namespace mc::cinematic
