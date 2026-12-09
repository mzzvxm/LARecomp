#if defined(LARECOMP_HAS_GPU) && !defined(REXGLUE_HAS_XEO3_TARGET)

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

#include "../capture_mode.h"
#include "../scene_runtime.h"
#include "director_internal.h"
#include "gpu/denoiser_reference_request.h"
#include "take_start.h"

namespace mc::cinematic::director {
namespace {

namespace reference = mcla::gpu::denoiser_reference;
using internal::Arg;
using internal::MakeSchema;
using Clock = std::chrono::steady_clock;

template <size_t N>
bool ReadWords(const Json& from, std::array<uint32_t, N>& words) {
    if (!from.is_array() || from.size() != N) return false;
    for (size_t i = 0; i < N; ++i) {
        const auto number = from.at(i).AsInt(-1);
        if (number < 0 || number > std::numeric_limits<uint32_t>::max()) return false;
        words[i] = static_cast<uint32_t>(number);
    }
    return true;
}

bool Held(double time, const std::string& path) {
    const auto scene = GetSceneTransport();
    return scene.state == SceneState::kRunning && scene.held && scene.frozen && !scene.pending_steps &&
           scene.t == time && SceneFilePath() == path && internal::WorldSettled(0, 3, nullptr);
}

void Deliver(const Request& request, const Responder& responder, reference::Payload payload, double time = -1) {
    const auto mark = request.args.StringOr("file", "");
    std::filesystem::path file;
    std::string error;
    if (!internal::ResolveWritePath(mark, false, &file, &error) || std::filesystem::exists(file)) {
        reference::Cancel();
        return responder.Fail(ErrorCode::kRefused, error.empty() ? "reference payload file already exists" : error);
    }
    const auto deadline = Clock::now() + std::chrono::duration<double>(std::min(295.0, request.timeout_s - 1.0));
    responder.Defer([file, path = SceneFilePath(), payload, time, deadline](const Responder& reply) {
        const bool source = payload == reference::Payload::kSource || payload == reference::Payload::kApplied;
        if ((!source && !Held(time, path)) || Clock::now() >= deadline) {
            reference::Cancel();
            return reply.Fail(ErrorCode::kStale, "the held pose changed or the reference request timed out");
        }
        std::string why;
        Json details;
        const auto result = reference::Poll(payload, why, details);
        if (!why.empty()) return reply.Fail(ErrorCode::kRefused, why, std::move(details));
        if (!result) return;
        const std::string bytes(reinterpret_cast<const char*>(result->bytes.data()), result->bytes.size());
        if (!internal::WriteTextFileAtomic(file, bytes, &why)) {
            reference::Cancel();
            return reply.Fail(ErrorCode::kFailed, why);
        }
        Json facts = result->facts;
        facts.Set("bytes", bytes.size());
        if (!source) facts.Set("held_time", time);
        reply.Done(std::move(facts));
    });
}

void RegisterDenoiserReference() {
    RegisterCommand(
        "reference.watch",
        [](const Request& request, const Responder& reply) {
            reference::Crop crop{};
            const int64_t offset = request.args.IntOr("offset", -1);
            if (!ReadWords(request.args.Get("crop"), crop) || offset < 1 || offset > 600 ||
                (request.args.Has("capture_apply") && !request.args.Get("capture_apply").is_bool())) {
                return reply.Fail(ErrorCode::kBadArgs, "reference.watch needs a crop and a running capture offset");
            }
            if (CaptureTakeActive()) return reply.Fail(ErrorCode::kRefused, "arm the crop before the running take begins");
            if (const auto error = reference::Watch(crop, static_cast<uint32_t>(offset),
                                                   request.args.BoolOr("capture_apply", false)); !error.empty()) {
                return reply.Fail(ErrorCode::kRefused, error);
            }
            reply.Done();
        },
        MakeSchema("capture", "watch one bounce crop in the next running take",
                   {Arg("crop", ArgType::kArray, true, "[x,y,width,height] in effect pixels"),
                    Arg("offset", ArgType::kInt, true, "offset 1 through 600 in the next take"),
                    Arg("capture_apply", ArgType::kBool, false, "copy the scene-linear colour around diffuse apply")}, "{}"));
    RegisterCommand(
        "reference.ready",
        [](const Request& request, const Responder& reply) {
            constexpr int64_t kStableFrames = 24;
            const auto scene = GetSceneTransport();
            const auto path = SceneFilePath();
            if (!reference::Active() || !scene.held || !scene.frozen || CaptureTakeActive() || reference::ReplayFeeding()) {
                return reply.Fail(ErrorCode::kRefused, "reference.ready needs a held authored scene before capture, without bounce replay");
            }
            reference::WaitForCity();
            const auto deadline = Clock::now() + std::chrono::duration<double>(std::min(180.0, request.timeout_s - 1.0));
            reply.Defer([t = scene.t, path, deadline](const Responder& r) {
                auto facts = reference::CityStatus();
                const auto streaming = ReadTakeStreaming();
                const auto guest_ready = streaming.Ready();
                facts.Set("guest_streaming_known", guest_ready.has_value());
                facts.Set("guest_streaming_ready", guest_ready == true);
                facts.Set("guest_streaming_empty", streaming.Empty());
                if (guest_ready.has_value()) {
                    facts.Set("guest_pending_distance", streaming.pending_distance);
                    facts.Set("guest_load_radius", streaming.radius);
                    facts.Set("guest_quiet_updates", streaming.clear_updates);
                }
                if (Clock::now() >= deadline) {
                    return r.Fail(ErrorCode::kRefused, "the ray scene did not settle before capture: " + facts.Dump());
                }
                const auto current = GetSceneTransport();
                if (!current.held || !current.frozen || current.t != t || SceneFilePath() != path ||
                    CaptureTakeActive() || reference::ReplayFeeding()) {
                    return r.Fail(ErrorCode::kStale, "the scene changed while waiting for the running capture's ray scene");
                }
                if (guest_ready != true) {
                    reference::WaitForCity();
                    return;
                }
                if (facts.IntOr("stable_frames", 0) >= kStableFrames && Held(t, path)) {
                    reference::EndCityWait();
                    r.Done(std::move(facts));
                }
            });
        },
        MakeSchema("capture", "wait for the take starter's streaming rule and 24 consecutive steady bounce frames",
                   {}, "ray scene readiness", true));
    RegisterCommand(
        "reference.source",
        [](const Request& request, const Responder& reply) { Deliver(request, reply, reference::Payload::kSource); },
        MakeSchema("capture", "retrieve the captured bounce crop and its render facts",
                   {Arg("file", ArgType::kString, true, "new file under the Director write root")}, "source receipt", true));
    RegisterCommand(
        "reference.applied",
        [](const Request& request, const Responder& reply) { Deliver(request, reply, reference::Payload::kApplied); },
        MakeSchema("capture", "retrieve the FP16 crops before and after the bounce apply draw",
                   {Arg("file", ArgType::kString, true, "new file under the Director write root")}, "apply receipt", true));
    RegisterCommand(
        "reference.stage",
        [](const Request& request, const Responder& reply) {
            const auto t = request.args.NumberOr("t", -1);
            const auto frame = request.args.IntOr("source_frame", -1);
            const auto update = request.args.IntOr("source_update", -1);
            const auto rays = request.args.IntOr("rays", 0);
            reference::Seeds seeds{};
            if (!std::isfinite(t) || t < 0 || frame < 0 || update < 0 || rays <= 0 || rays > 4096 ||
                !ReadWords(request.args.Get("seeds"), seeds)) {
                return reply.Fail(ErrorCode::kBadArgs, "reference.stage needs a held time, source frame/update and sixteen batch seeds");
            }
            if (!Held(t, SceneFilePath()) || CaptureTakeActive()) {
                return reply.Fail(ErrorCode::kRefused, "reference.stage needs a settled held pose and no ordinary capture");
            }
            const auto error = reference::Stage(seeds, static_cast<uint32_t>(rays), frame, update);
            if (!error.empty()) return reply.Fail(ErrorCode::kRefused, error);
            Deliver(request, reply, reference::Payload::kStage, t);
        },
        MakeSchema("capture", "trace a cumulative stage of independent batches at a held bounce pose",
                   {Arg("t", ArgType::kNumber, true, "held scene seconds"),
                    Arg("source_frame", ArgType::kInt, true, "running effect dispatch"),
                    Arg("source_update", ArgType::kInt, true, "running capture update"),
                    Arg("rays", ArgType::kInt, true, "cumulative rays per group"),
                    Arg("seeds", ArgType::kArray, true, "16 distinct nonzero uint32 batch keys"),
                    Arg("file", ArgType::kString, true, "new file under the Director write root")}, "stage receipt", true));
    RegisterCommand(
        "reference.live",
        [](const Request& request, const Responder& reply) {
            const auto t = request.args.NumberOr("t", -1);
            const auto frames = request.args.IntOr("frames", 0);
            if (!std::isfinite(t) || t < 0 || frames < 256 || frames > 600 ||
                (request.args.Has("hold_probes") && !request.args.Get("hold_probes").is_bool())) {
                return reply.Fail(ErrorCode::kBadArgs, "reference.live needs a held time and 256 through 600 live frames");
            }
            if (!Held(t, SceneFilePath()) || CaptureTakeActive()) {
                return reply.Fail(ErrorCode::kRefused, "reference.live needs a settled held pose and no ordinary capture");
            }
            const auto error = reference::Live(static_cast<uint32_t>(frames), request.args.BoolOr("hold_probes", true));
            if (!error.empty()) return reply.Fail(ErrorCode::kRefused, error);
            Deliver(request, reply, reference::Payload::kLive, t);
        },
        MakeSchema("capture", "average the live bounce signal in the verified held crop",
                   {Arg("t", ArgType::kNumber, true, "held scene seconds"),
                    Arg("frames", ArgType::kInt, true, "consecutive live trace frames"),
                    Arg("hold_probes", ArgType::kBool, false, "bind the source probe copy to the live trace"),
                    Arg("file", ArgType::kString, true, "new file under the Director write root")}, "live receipt", true));
    RegisterCommand(
        "reference.restart",
        [](const Request&, const Responder& reply) {
            const auto error = reference::Restart();
            if (!error.empty()) return reply.Fail(ErrorCode::kRefused, error);
            reply.Done();
        }, MakeSchema("capture", "clear accumulated rays and retain the source and probe snapshot", {}, "{}"));
    RegisterCommand(
        "reference.cancel",
        [](const Request&, const Responder& reply) {
            reference::Cancel();
            reply.Done();
        }, MakeSchema("capture", "end the bounce reference session", {}, "{}"));
}

const bool kRegistered = (RegisterDenoiserReference(), true);

}  // namespace
}  // namespace mc::cinematic::director

#endif
