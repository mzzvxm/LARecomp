// wheel_shift.h over a stand-in for guest memory: a wheel must move away from
// the car whatever its steering angle is.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "wheel_shift.h"

using namespace wheel_matrices;

namespace {

int checks = 0, failures = 0;

#define CHECK(condition)                                             \
    do {                                                             \
        ++checks;                                                    \
        if (!(condition)) {                                          \
            ++failures;                                              \
            std::printf("FAIL line %d: %s\n", __LINE__, #condition); \
        }                                                            \
    } while (0)

constexpr uint32_t kModel = 0x100;
constexpr float kDegree = 0.017453292f;

struct Car {
    float track, wheelbase;
};

// The four wheels of a car turned by `heading`, front pair steered by `steer`.
// The axles of the left wheels point the other way when `mirrored`.
std::vector<uint8_t> Place(const Car& car, const WheelBlock& block, float heading, float steer, bool mirrored,
                           int wheels = 4) {
    std::vector<uint8_t> memory(kModel + 4096, 0);
    for (int i = 0; i < wheels; ++i) {
        const float side = (i & 1) ? 1.0f : -1.0f, along = i < 2 ? -0.5f : 0.5f;
        const float x = side * car.track * 0.5f, z = along * car.wheelbase;
        const float turn = heading + (i < 2 ? steer : 0.0f), sign = mirrored ? side : 1.0f;
        const uint32_t m = kModel + block.base + block.stride * uint32_t(i);
        WriteBEFloat(memory.data(), m + 0, sign * std::cos(turn));
        WriteBEFloat(memory.data(), m + 8, sign * -std::sin(turn));
        WriteBEFloat(memory.data(), m + kMatrixRow3 + 0, x * std::cos(heading) + z * std::sin(heading) + 500.0f);
        WriteBEFloat(memory.data(), m + kMatrixRow3 + 4, 20.0f);
        WriteBEFloat(memory.data(), m + kMatrixRow3 + 8, -x * std::sin(heading) + z * std::cos(heading) - 300.0f);
    }
    return memory;
}

// How far wheel `i` moved to its own side of the car.
float Outward(const std::vector<uint8_t>& before, const std::vector<uint8_t>& after, const WheelBlock& block, int i,
              float heading) {
    const uint32_t row3 = kModel + block.base + block.stride * uint32_t(i) + kMatrixRow3;
    const Vec3 a = ReadVec3(before.data(), row3), b = ReadVec3(after.data(), row3);
    const float across = (b.x - a.x) * std::cos(heading) - (b.z - a.z) * std::sin(heading);
    return (i & 1) ? across : -across;
}

}  // namespace

int main() {
    const Car cars[] = {{1.70f, 3.30f}, {1.65f, 2.95f}, {1.43f, 2.33f}};
    for (const Car& car : cars) {
        for (const WheelBlock& block : kBlocks) {
            for (int mirrored = 0; mirrored < 2; ++mirrored) {
                for (float heading : {0.0f, 1.1f, 2.9f}) {
                    for (int degrees = -50; degrees <= 50; degrees += 5) {
                        const float steer = float(degrees) * kDegree;
                        const auto before = Place(car, block, heading, steer, mirrored != 0);
                        auto after = before;
                        ShiftBlock(after.data(), kModel, block, 5, 3, 0.01f);
                        for (int i = 0; i < 4; ++i) {
                            const float wanted = i < 2 ? 0.05f * std::cos(steer) : 0.03f;
                            CHECK(std::fabs(Outward(before, after, block, i, heading) - wanted) < 0.0005f);
                        }
                        after = before;
                        ShiftBlock(after.data(), kModel, block, -5, 0, 0.01f);
                        CHECK(Outward(before, after, block, 0, heading) < 0.0f);
                        CHECK(Outward(before, after, block, 1, heading) < 0.0f);
                        CHECK(Outward(before, after, block, 2, heading) == 0.0f);
                    }
                }
            }
        }
    }
    // One usable wheel gives no direction, so nothing moves.
    const auto lone = Place(cars[0], kBlocks[0], 0.0f, 0.0f, false, 1);
    auto same = lone;
    ShiftBlock(same.data(), kModel, kBlocks[0], 5, 5, 0.01f);
    CHECK(same == lone);

    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
