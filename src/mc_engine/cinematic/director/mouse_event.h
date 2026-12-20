#pragma once

#include <SDL3/SDL.h>
#include <cstdint>
#include <string_view>

namespace mc::cinematic::director::internal {

// Construct an event for the game's window; queuing it does not move the OS pointer.
inline bool MakeMouseEvent(SDL_Event& event, uint32_t window, std::string_view action, int64_t button,
                           int64_t x, int64_t y, int64_t dx, int64_t dy, int64_t buttons) {
    if (!window || x < -32768 || x > 32768 || y < -32768 || y > 32768 ||
        dx < -4096 || dx > 4096 || dy < -4096 || dy > 4096 || buttons < 0 || buttons > 7) return false;
    event = {};
    if (action == "wheel") {
        if (button != 0 || buttons != 0 || dx < -32 || dx > 32 || dy < -32 || dy > 32) return false;
        event.type = SDL_EVENT_MOUSE_WHEEL;
        event.wheel.windowID = window;
        event.wheel.x = static_cast<float>(dx);
        event.wheel.y = static_cast<float>(dy);
        event.wheel.mouse_x = static_cast<float>(x);
        event.wheel.mouse_y = static_cast<float>(y);
        return true;
    }
    if (action == "move") {
        if (button != 0) return false;
        event.type = SDL_EVENT_MOUSE_MOTION;
        event.motion.windowID = window;
        event.motion.state = static_cast<uint32_t>(buttons);
        event.motion.x = static_cast<float>(x);
        event.motion.y = static_cast<float>(y);
        event.motion.xrel = static_cast<float>(dx);
        event.motion.yrel = static_cast<float>(dy);
        return true;
    }
    if ((action != "down" && action != "up") || (button != 1 && button != 3)) return false;
    event.type = action == "down" ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    event.button.windowID = window;
    event.button.button = static_cast<uint8_t>(button);
    event.button.down = action == "down";
    event.button.clicks = 1;
    event.button.x = static_cast<float>(x);
    event.button.y = static_cast<float>(y);
    return true;
}

}  // namespace mc::cinematic::director::internal
