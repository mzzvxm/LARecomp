#include "tire_deflection.h"

int main() {
    for (int rate = 30; rate <= 240; rate += 30) {
        const float dt = 0.5f / rate;
        for (int sign = -1; sign <= 1; sign += 2) {
            if (mc::ReachesSlidingLimit(sign * 0.08, sign * 6 * dt, dt) != (rate > 30)) return 1;
            if (mc::ReachesSlidingLimit(sign * 0.11, sign * 6 * dt, dt)) return 2;
        }
    }
    if (mc::ReachesSlidingLimit(0.01, 0.02, 0) || mc::ReachesSlidingLimit(0.01, 0.02, 1.f / 60)) return 3;
}
