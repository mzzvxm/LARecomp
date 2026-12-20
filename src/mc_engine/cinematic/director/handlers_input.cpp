#ifndef REXGLUE_HAS_XEO3_TARGET

#include "director_internal.h"
#include "mc_engine/input/synthetic_start.h"

#include <limits>
#include <atomic>
#include <memory>

#ifdef LARECOMP_SHARED_SDL
#include <SDL3/SDL.h>
#include <rex/ui/ui_system.h>
#include "mc_engine/sdk_access.h"
#include "mouse_event.h"
#endif

namespace mc::cinematic::director::internal {
namespace {

using larecomp::input::SyntheticPadState;

constexpr int64_t kMaxHoldMs = 60000;

constexpr struct {
    std::string_view name;
    uint16_t bit;
} kButtons[] = {
    {"a", 0x1000}, {"b", larecomp::input::kXInputB}, {"x", 0x4000}, {"y", 0x8000},
    {"dpad_up", 0x0001}, {"dpad_down", 0x0002}, {"dpad_left", 0x0004}, {"dpad_right", 0x0008},
    {"start", larecomp::input::kXInputStart}, {"back", 0x0020},
    {"left_thumb", 0x0040}, {"right_thumb", 0x0080},
    {"left_shoulder", 0x0100}, {"right_shoulder", 0x0200}, {"guide", 0x0400},
};

template <typename T>
bool ReadAxis(const Json& args, std::string_view name, std::optional<T>& axis) {
    const Json* value = args.Find(name);
    if (!value) return true;
    const int64_t n = value->AsInt();
    if (n < std::numeric_limits<T>::min() || n > std::numeric_limits<T>::max()) return false;
    axis = static_cast<T>(n);
    return true;
}

void HoldPad(const Responder& r, int64_t hold_ms, const SyntheticPadState& pad) {
    const bool accepted = larecomp::input::Synthetic().TryRequest(larecomp::input::SyntheticNowMs(), hold_ms, pad);
    Json result = Json::Object();
    result.Set("accepted", accepted);
    r.Done(std::move(result));
}

}  // namespace

void RegisterInputCommands() {
#ifdef LARECOMP_SHARED_SDL
    // Director input is enabled only by its debug setting. Queue an SDL key
    // event for the game's window, through the same SDL driver as a real key.
    static const bool key = RegisterCommand(
        "input.key_event",
        [](const Request& req, const Responder& r) {
            const auto scancode = req.args.IntOr("scancode", 0);
            auto* ui = larecomp::sdk::UI();
            if (scancode <= 0 || scancode >= SDL_SCANCODE_COUNT || !ui || !ui->HasWindow())
                return r.Fail(ErrorCode::kBadArgs, "input.key_event: invalid scancode or no window");
            const bool down = req.args.BoolOr("down", false);
            auto posted = std::make_shared<std::atomic<int>>(0);
            r.Defer([posted](const Responder& reply) {
                const int result = posted->load();
                if (result > 0) reply.Done();
                else if (result < 0) reply.Fail(ErrorCode::kFailed, "input.key_event: could not queue event for one game window");
            });
            ui->PostTask([scancode, down, posted] {
                int count = 0;
                SDL_Window** windows = SDL_GetWindows(&count);
                bool ok = false;
                if (count == 1 && windows && windows[0]) {
                    SDL_Event event{};
                    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
                    event.key.windowID = SDL_GetWindowID(windows[0]);
                    event.key.scancode = static_cast<SDL_Scancode>(scancode);
                    event.key.down = down;
                    ok = SDL_PushEvent(&event);
                }
                SDL_free(windows);
                posted->store(ok ? 1 : -1);
            });
        },
        MakeSchema("input", "Queue a keyboard event for the game window",
                   {Arg("scancode", ArgType::kInt, true, "SDL scancode"),
                    Arg("down", ArgType::kBool, true, "true for press, false for release")}, "{}"));
    (void)key;

    static const bool mouse = RegisterCommand(
        "input.mouse_event",
        [](const Request& req, const Responder& r) {
            const std::string action = req.args.StringOr("action", "");
            const int64_t button = req.args.IntOr("button", 0);
            const int64_t x = req.args.IntOr("x", 0), y = req.args.IntOr("y", 0);
            const int64_t dx = req.args.IntOr("dx", 0), dy = req.args.IntOr("dy", 0);
            const int64_t buttons = req.args.IntOr("buttons", 0);
            auto* ui = larecomp::sdk::UI();
            SDL_Event checked{};
            if (!ui || !ui->HasWindow() || !MakeMouseEvent(checked, 1, action, button, x, y, dx, dy, buttons))
                return r.Fail(ErrorCode::kBadArgs, "input.mouse_event: invalid event or no window");
            auto posted = std::make_shared<std::atomic<int>>(0);
            r.Defer([posted](const Responder& reply) {
                const int result = posted->load();
                if (result > 0) reply.Done();
                else if (result < 0) reply.Fail(ErrorCode::kFailed, "input.mouse_event: could not queue event for one game window");
            });
            ui->PostTask([action, button, x, y, dx, dy, buttons, posted] {
                int count = 0;
                SDL_Window** windows = SDL_GetWindows(&count);
                SDL_Event event{};
                const bool ok = count == 1 && windows && windows[0] &&
                    MakeMouseEvent(event, SDL_GetWindowID(windows[0]), action, button, x, y, dx, dy, buttons) && SDL_PushEvent(&event);
                SDL_free(windows);
                posted->store(ok ? 1 : -1);
            });
        },
        MakeSchema("input", "Queue a mouse event for the game window",
                   {Arg("action", ArgType::kString, true, "down, up, move or wheel"),
                    Arg("button", ArgType::kInt, false, "1 left, 3 right, 0 for motion"),
                    Arg("x", ArgType::kInt, false, "window X"), Arg("y", ArgType::kInt, false, "window Y"),
                    Arg("dx", ArgType::kInt, false, "relative X"), Arg("dy", ArgType::kInt, false, "relative Y"),
                    Arg("buttons", ArgType::kInt, false, "SDL button mask for motion")}, "{}"));
    (void)mouse;
#endif
    static const bool start = RegisterCommand(
        "input.press_start",
        [](const Request&, const Responder& r) {
            HoldPad(r, larecomp::input::SyntheticPad::kStartMs, {.buttons = larecomp::input::kXInputStart});
        },
        MakeSchema("input", "Press Start once on the title screen or open the game's pause menu in free roam", {}, "{accepted:bool}"));
    static const bool hold = RegisterCommand(
        "input.hold",
        [](const Request& req, const Responder& r) {
            const int64_t hold_ms = req.args.IntOr("hold_ms", 0);
            if (hold_ms < 1 || hold_ms > kMaxHoldMs) {
                return r.Fail(ErrorCode::kBadArgs, "input.hold: hold_ms must be between 1 and 60000");
            }
            SyntheticPadState pad;
            if (const Json* button = req.args.Find("button")) {
                for (const auto& [name, bit] : kButtons) {
                    if (name == button->AsString()) {
                        pad.buttons = bit;
                        break;
                    }
                }
                if (!pad.buttons) return r.Fail(ErrorCode::kBadArgs, "input.hold: unknown button '" + button->AsString() + "'");
            }
            if (!ReadAxis(req.args, "lx", pad.lx) || !ReadAxis(req.args, "ly", pad.ly) ||
                !ReadAxis(req.args, "rx", pad.rx) || !ReadAxis(req.args, "ry", pad.ry)) {
                return r.Fail(ErrorCode::kBadArgs, "input.hold: stick axes must be between -32768 and 32767");
            }
            if (!ReadAxis(req.args, "lt", pad.lt) || !ReadAxis(req.args, "rt", pad.rt)) {
                return r.Fail(ErrorCode::kBadArgs, "input.hold: triggers must be between 0 and 255");
            }
            if (!pad.buttons && !pad.lx && !pad.ly && !pad.rx && !pad.ry && !pad.lt && !pad.rt) {
                return r.Fail(ErrorCode::kBadArgs, "input.hold: supply a button or at least one axis or trigger");
            }
            HoldPad(r, hold_ms, pad);
        },
        MakeSchema("input", "Hold controller input for the given time and at least six successful polls. Returns accepted=false until the previous hold releases.",
                   {Arg("hold_ms", ArgType::kInt, true, "1 through 60000 milliseconds"),
                    Arg("button", ArgType::kString, false, "a, b, x, y, dpad_up, dpad_down, dpad_left, dpad_right, start, back, left_thumb, right_thumb, left_shoulder, right_shoulder, guide"),
                    Arg("lx", ArgType::kInt, false, "left stick X, -32768 through 32767"),
                    Arg("ly", ArgType::kInt, false, "left stick Y, -32768 through 32767"),
                    Arg("rx", ArgType::kInt, false, "right stick X, -32768 through 32767"),
                    Arg("ry", ArgType::kInt, false, "right stick Y, -32768 through 32767"),
                    Arg("lt", ArgType::kInt, false, "left trigger, 0 through 255"),
                    Arg("rt", ArgType::kInt, false, "right trigger, 0 through 255")},
                   "{accepted:bool}"));
    (void)start;
    (void)hold;
}

}  // namespace mc::cinematic::director::internal

#endif
