#ifndef REXGLUE_HAS_XEO3_TARGET

#include "director_internal.h"
#include "mc_engine/input/synthetic_start.h"

namespace mc::cinematic::director::internal {

void RegisterInputCommands() {
    static const bool registered = RegisterCommand(
        "input.press_start",
        [](const Request&, const Responder& r) {
            const bool accepted = !larecomp::input::Synthetic().Pending();
            if (accepted) larecomp::input::PressPadStart();
            Json result = Json::Object();
            result.Set("accepted", accepted);
            r.Done(std::move(result));
        },
        MakeSchema("input", "Press Start once on the title screen or open the game's pause menu in free roam", {}, "{accepted:bool}"));
    (void)registered;
}

}  // namespace mc::cinematic::director::internal

#endif
