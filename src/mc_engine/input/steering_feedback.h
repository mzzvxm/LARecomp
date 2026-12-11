#pragma once
#include <cstdint>

// The ramp carries its own precision; the guest control remains the decoded byte.
namespace mc::steering_feedback {
class State {
public:
    void Begin(uint32_t control, bool online, float decoded) {
        active_ = online && control != 0;
        if (!active_ || control != control_ || !valid_ || decoded != decoded_) valid_ = false;
        control_ = control;
        pending_ = false;
    }
    void Save(uint32_t control, float value) {
        pending_ = active_ && control == control_;
        if (pending_) precise_ = value;
    }
    void Encoded(uint32_t control, float decoded) {
        valid_ = pending_ && active_ && control == control_;
        if (valid_) decoded_ = decoded;
        pending_ = false;
    }
    double Ramp(uint32_t control, double loaded) const {
        return active_ && valid_ && control == control_ && float(loaded) == decoded_ ? precise_ : loaded;
    }
    float Accumulator() const { return valid_ ? precise_ : decoded_; }
private:
    uint32_t control_ = 0;
    float precise_ = 0, decoded_ = 0;
    bool active_ = false, valid_ = false, pending_ = false;
};
}
