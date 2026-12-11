#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

// Compile the actual hook entry points against a fake big-endian guest memory.
#define STEERING_FEEDBACK_HOST_TEST
#include "steering_feedback.cpp"

static void Check(bool ok) { if (!ok) std::abort(); }
static void Write(uint8_t* b, uint32_t a, float f) {
    uint32_t v; std::memcpy(&v, &f, sizeof v);
    for (int i = 0; i != 4; ++i) b[a + i] = uint8_t(v >> (24 - 8 * i));
}

static double Run(float direction, const std::vector<float>& steps, bool swapped = false, bool no_ramp = false,
                  bool no_save = false, bool no_encoded = false) {
    uint8_t memory[1024]{}; test_base = memory;
    PPCRegister control, session, first, second;
    control.u32 = 128; session.u32 = 0;
    SteeringFeedbackBegin(control, session); // end any previous session
    session.u32 = 1;
    double time = 0;
    for (int i = 0; i < 5000; ++i) {
        SteeringFeedbackBegin(control, session);
        first.f64 = ReadGuestF32(memory, control.u32 + 24);
        second.f64 = first.f64;
        if (!no_ramp) {
            SteeringFeedbackRamp(control, first);
            SteeringFeedbackRamp(control, second);
        }
        Check(first.f64 == second.f64);
        const float dt = steps[i % steps.size()];
        const float next = std::clamp(float(first.f64) + direction * .25f * dt, -.5f, .5f);
        Write(memory, control.u32 + 24, next);
        if (swapped) SteeringFeedbackEncoded(control); else if (!no_save) SteeringFeedbackSave(control);
        const int byte = int(std::clamp(next, -1.0f, 1.0f) * 127);
        Check(byte >= -127 && byte <= 127);
        const float decoded = float(byte) / 127.0f;
        memory[control.u32 + 131] = uint8_t(int8_t(byte));
        Write(memory, control.u32 + 24, decoded);
        if (swapped) SteeringFeedbackSave(control); else if (!no_encoded) SteeringFeedbackEncoded(control);
        // The later vehicle tick copies the same decoded control.
        Write(memory, 512 + 132, ReadGuestF32(memory, control.u32 + 24));
        Check(ReadGuestF32(memory, control.u32 + 24) == decoded);
        Check(ReadGuestF32(memory, 512 + 132) == decoded);
        time += dt;
        if (std::fabs(next) >= .5f) return time;
    }
    return time;
}

int main() {
    std::filesystem::path config = "larecomp_config.toml";
    if (!std::filesystem::exists(config))
        config = std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path() / "larecomp_config.toml";
    std::ifstream file(config);
    Check(bool(file));
    std::string hooks((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    hooks.erase(std::remove(hooks.begin(), hooks.end(), '\r'), hooks.end());
    for (const char* hook : {
        "address = 0x822A29A4\nname = \"SteeringFeedbackBegin\"\nregisters = [\"r31\", \"r3\"]",
        "address = 0x822A155C\nname = \"SteeringFeedbackRamp\"\nregisters = [\"r31\", \"f29\"]",
        "address = 0x822A1660\nname = \"SteeringFeedbackRamp\"\nregisters = [\"r31\", \"f0\"]",
        "address = 0x822A3834\nname = \"SteeringFeedbackSave\"\nregisters = [\"r31\"]",
        "address = 0x822A383C\nname = \"SteeringFeedbackEncoded\"\nregisters = [\"r31\"]"})
        Check(hooks.find(hook) != std::string::npos);
    for (float direction : {-1.0f, 1.0f}) {
        // At 30 fps the original byte feedback itself loses a fraction of each step.
        const double original_30 = Run(direction, {1.f / 30}, false, true);
        Check(original_30 >= 2.0 && original_30 <= 2.15);
        std::printf("direction %.0f: original 30 fps target %.6f s\n", direction, original_30);
        for (const auto& steps : std::vector<std::vector<float>>{
                 {.007f, .010f, .018f}, {1.f / 60}, {1.f / 120}, {1.f / 240}}) {
            const double reached = Run(direction, steps);
            std::printf("  fixed target %.6f s\n", reached);
            Check(reached >= 1.99 && reached <= 2.04);
            Check(std::fabs(reached - original_30) <= .15);
            Check(Run(direction, steps, true) > 2.1);
            Check(Run(direction, steps, false, true) > 2.1);
            Check(Run(direction, steps, false, false, true) > 2.1);
            Check(Run(direction, steps, false, false, false, true) > 2.1);
        }
    }
    // A remote control update must not clear the local accumulator; leaving the
    // session or changing the guest value must clear it.
    uint8_t memory[1024]{}; test_base = memory;
    PPCRegister local, remote, online, offline, value;
    local.u32 = 128; remote.u32 = 320; online.u32 = 1;
    memory[remote.u32 + 99] = 1; // remote control index, big-endian
    SteeringFeedbackBegin(local, offline);
    SteeringFeedbackBegin(local, online);
    Write(memory, local.u32 + 24, .004f);
    SteeringFeedbackSave(local);
    Write(memory, local.u32 + 24, 0);
    SteeringFeedbackEncoded(local);
    SteeringFeedbackBegin(remote, online);
    SteeringFeedbackBegin(local, online);
    SteeringFeedbackRamp(local, value);
    Check(float(value.f64) == .004f);
    SteeringFeedbackBegin(local, offline);
    value.f64 = 0; SteeringFeedbackRamp(local, value);
    Check(value.f64 == 0);
    SteeringFeedbackBegin(local, online);
    value.f64 = 0; SteeringFeedbackRamp(local, value);
    Check(value.f64 == 0);
    Write(memory, local.u32 + 24, .005f);
    SteeringFeedbackSave(local);
    Write(memory, local.u32 + 24, 0);
    SteeringFeedbackEncoded(local);
    Write(memory, local.u32 + 24, .25f);
    SteeringFeedbackBegin(local, online);
    value.f64 = .25; SteeringFeedbackRamp(local, value);
    Check(value.f64 == .25);
    std::puts("steering_feedback_test: PASS");
}
