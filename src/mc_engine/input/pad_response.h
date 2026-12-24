#pragma once
//
// STEERING RESPONSE and TRIGGER RESPONSE (input/pad_response.cpp). The game's update thread only.
//
#include <cstdint>

namespace mc::pad_response {

// Round the vehicle's control update (sub_822A2988, wrapped in steering_trace.cpp).
class ControlScope {
public:
    ControlScope(uint8_t* base, uint32_t control);
    ~ControlScope();
    ControlScope(const ControlScope&) = delete;
    ControlScope& operator=(const ControlScope&) = delete;
};

// Round the game's read of an action value (sub_822A4BB8, wrapped in hooks/camera.cpp).
class ReadScope {
public:
    explicit ReadScope(uint32_t returns_to);
    ~ReadScope();
    ReadScope(const ReadScope&) = delete;
    ReadScope& operator=(const ReadScope&) = delete;
    void Done(double value);  // what the read gave, for the log

private:
    int input_;
};

}  // namespace mc::pad_response
