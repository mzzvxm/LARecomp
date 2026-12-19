#pragma once

#include <functional>
#include <utility>
#include "director.h"

namespace mc::cinematic::director {

// Keep the reply pending until the game camera reports the requested rig.
inline void RequestNativeCameraRig(const Responder& responder, int rig, bool world_held,
                                   std::function<int()> current_rig, std::function<void(int)> request_rig) {
    if (world_held && current_rig() != rig) {
        responder.Fail(ErrorCode::kNotReady, "camera.rig changes only while the scene plays");
        return;
    }
    request_rig(rig);
    responder.Defer([rig, current_rig = std::move(current_rig)](const Responder& deferred) {
        if (current_rig() != rig) return;
        Json out = Json::Object();
        out.Set("rig", rig);
        deferred.Done(std::move(out));
    });
}

}  // namespace mc::cinematic::director
