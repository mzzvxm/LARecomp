#include "keyboard_capture.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

using larecomp::keyboard_menu::CaptureGate;

int main() {
    CaptureGate gate;
    // Both serial orders remain valid when the threads do not overlap.
    gate.begin();
    if (!gate.event(80, true, false)) return 1;
    gate.finish();
    if (!gate.event(80, false, false) || gate.active()) return 1;
    gate.begin();
    gate.finish();
    if (gate.event(81, true, false) || gate.event(81, false, false) || gate.active()) return 1;
    std::atomic<unsigned> round{0}, completed{0}, delay{0};
    std::atomic<bool> stop{false};
    std::thread finisher([&] {
        unsigned seen = 0;
        while (!stop.load()) {
            if (round.load() == seen) continue;
            ++seen;
            for (unsigned i = 0, n = delay.load(); i < n; ++i) std::atomic_signal_fence(std::memory_order_seq_cst);
            gate.finish();
            completed.store(seen);
        }
    });
    unsigned sequence = 0, failures = 0, counts[2]{};
    unsigned random = 1234567;
    auto next = [&] { random ^= random << 13; random ^= random >> 17; random ^= random << 5; return random; };
    for (int scenario = 0; scenario != 2; ++scenario) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        while (std::chrono::steady_clock::now() < end) {
            gate.begin();
            if (scenario == 0 && !gate.event(80, true, false)) ++failures;
            delay.store(next() % 48);
            round.store(++sequence);
            for (unsigned i = 0, n = next() % 48; i < n; ++i) std::atomic_signal_fence(std::memory_order_seq_cst);
            const bool event = gate.event(scenario == 0 ? 80 : 81, scenario != 0, false);
            while (completed.load() != sequence) {}
            if (scenario == 0) {
                if (!event) ++failures;
            } else if (event != gate.event(81, false, false)) ++failures;
            if (gate.active()) ++failures;
            gate.focus_lost();
            ++counts[scenario];
        }
    }
    stop.store(true);
    finisher.join();
    std::printf("capture stress: release=%u, new press=%u, failures=%u\n", counts[0], counts[1], failures);
    return failures ? 1 : 0;
}
