#pragma once

#include <cmath>
#include <functional>

#include "../car_spawn.h"
#include "director.h"

namespace mc::cinematic::director {

struct PlayerModelOps {
    std::function<bool()> ready;
    std::function<bool(const std::string&)> is_stock;
    std::function<std::shared_ptr<PlayerModelResult>(const CarCommand&, int64_t)> swap;
    std::function<std::shared_ptr<PlayerModelResult>()> restore;
};

inline void HandlePlayerModel(const Request& req, const Responder& r, const PlayerModelOps& ops) {
    if (req.args.Has("restore") && !req.args.Get("restore").is_bool()) {
        return r.Fail(ErrorCode::kBadArgs, "restore must be true or false");
    }
    const bool restore = req.args.Get("restore").AsBool();
    const bool has_model = req.args.Has("model");
    const bool has_paint = req.args.Has("paint");
    if (restore == has_model || (restore && has_paint)) {
        return r.Fail(ErrorCode::kBadArgs, "give a stock model with optional paint, or restore:true");
    }
    CarCommand cmd;
    if (!restore) {
        std::vector<std::string> words{"player", "model", req.args.StringOr("model", "")};
        if (has_paint) {
            const double paint = req.args.Get("paint").AsNumber(-1.0);
            if (!(paint >= 0.0 && paint <= car_verbs_detail::kMaxPaint && std::floor(paint) == paint)) {
                return r.Fail(ErrorCode::kBadArgs, "paint needs a whole number from 0 to 9999");
            }
            words.insert(words.end(), {"paint", std::to_string(static_cast<int>(paint))});
        }
        std::string error;
        if (ParseCarCommand(words, &cmd, &error) != CarParse::kOk) return r.Fail(ErrorCode::kBadArgs, error);
    }
    if (!ops.ready()) return r.Fail(ErrorCode::kNotReady, "the player must be driving in unpaused free roam");
    if (!restore && !ops.is_stock(cmd.model)) return r.Fail(ErrorCode::kBadArgs, "unknown stock vehicle '" + cmd.model + "'; use cars.list catalogue=true");
    const auto timeout_ms = static_cast<int64_t>(std::ceil(1000.0 * req.timeout_s));
    const auto result = restore ? ops.restore() : ops.swap(cmd, timeout_ms);
    if (!result) return r.Fail(ErrorCode::kNotReady, "the player's car is already being dressed");
    r.Defer([result, model = cmd.model, restore](const Responder& reply) {
        if (!result->done) return;
        if (!result->error.empty()) return reply.Fail(ErrorCode::kFailed, result->error);
        Json res = Json::Object();
        if (restore) res.Set("restored", true);
        else res.Set("model", model);
        reply.Done(std::move(res));
    });
}

inline Schema PlayerModelSchema() {
    return {"cars", "dress the player with a stock model in free roam, or restore the original car",
            {{"model", ArgType::kString, false, ""}, {"paint", ArgType::kInt, false, "paint seed, 0 to 9999"},
             {"restore", ArgType::kBool, false, "return the original garage car"}}, "{model} or {restored}"};
}

}  // namespace mc::cinematic::director
