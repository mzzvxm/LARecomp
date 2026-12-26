// Force feedback's engine (wheel_ffb.cpp) on a made-up wheel, whose force goes to the log and no device. io_test/
// stands in for the settings and the log. Exit 0 = passed.

#include "wheel_ffb.h"

#include "larecomp_log.h"
#include "settings/larecomp_settings.h"

#include <cstdio>
#include <cstdlib>
#include <string>

using namespace larecomp::wheel::ffb;
namespace settings = larecomp::settings;

namespace {

int g_failed = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (!(c)) {                                                    \
            std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_failed;                                                \
        }                                                              \
    } while (0)

Clock::time_point g_now = Clock::now();
uint64_t g_frame = 0;
float g_pos = 0.0f, g_speed = 20.0f;
int g_pull = 0;         // what the game works out each frame a car is driven
bool g_driven = true;   // a car is being driven

void Step() {
    g_now += std::chrono::milliseconds(4);
    if (g_driven) NoteCarDriven(g_pull, g_now);
    TickIn in{};
    in.now = g_now;
    in.pos = in.pos_raw = g_pos;
    in.focused = true;
    in.driving = true;
    in.frame = ++g_frame;
    in.speed_ms = g_speed;
    Tick(in);
}

void Run(int ms) {
    for (int t = 0; t < ms; t += 4) Step();
}

// The wheel goes to `to` over `ms`.
void Move(float to, int ms) {
    const float from = g_pos;
    for (int t = 4; t <= ms; t += 4) {
        g_pos = from + (to - from) * float(t) / float(ms);
        Step();
    }
    g_pos = to;
}

int Count(const char* part) {
    int n = 0;
    for (const std::string& line : wheel_io_test::Said()) n += line.find(part) != std::string::npos;
    return n;
}

// wheel_ffb_sign changed while the wheel is armed is taken at once, each time and only once.
void SignTakenLive() {
    DeviceOpened(true, 0, 0);
    Run(200);
    CHECK(Count("ffb armed") == 1 && Count("wheel_ffb_sign is now") == 0);
    int armed = 1, changes = 0;
    for (const char* mode : {"inverted", "normal", "auto", "inverted"}) {
        settings::wheel_ffb_sign.Set(mode);
        Run(200);
        CHECK(Count("wheel_ffb_sign is now") == ++changes);
        CHECK(Count("ffb armed") == ++armed);
    }
    Run(500);
    CHECK(Count("wheel_ffb_sign is now") == changes && Count("ffb armed") == armed);
    DeviceClosing();
}

// A constant force with no end, as the game keeps one for the pull against the tyres. `pull` > 0 pushes towards
// negative steering.
void Drive(const char* sign, int pull) {
    settings::wheel_ffb_sign.Set(sign);
    g_pos = 0.0f, g_speed = 20.0f, g_pull = 0, g_driven = true;
    DeviceOpened(true, 0, 0);
    int32_t words[kEffectWords] = {};
    words[0] = 1, words[1] = 1, words[4] = -1, words[11] = 60;
    PostEffect(false, words);
    PostOperation(1, true);
    g_pull = pull;
}

// The force comes in gently on a wheel just opened, and only while a car is driven.
void SoftAndOnlyDriven() {
    Drive("normal", 60);
    Run(200);
    CHECK(std::abs(TestOutput()) < 500);
    Run(14000);
    const int full = TestOutput();
    CHECK(full < -3000);
    g_driven = false;
    Run(600);
    CHECK(std::abs(TestOutput()) < 100);
    g_driven = true;
    Run(600);
    CHECK(TestOutput() == full);
    DeviceClosing();
}

// A wheel whose direction cannot be checked still gets the game's pushes, the usual way round.
void NoDirectionStillPlays() {
    TestCheckDirection(true);
    const int assumed = Count("could not tell which way");
    Drive("auto", 60);
    g_speed = 0.0f;  // parked: a check may be made
    Run(20000);
    g_speed = 20.0f;
    Run(14000);
    CHECK(Count("could not tell which way") > assumed);
    CHECK(TestOutput() > 3000);  // inverted
    DeviceClosing();
    TestCheckDirection(false);
}

// Turns a driver makes: quick to full lock and held, the game pushing back, several in a row. The direction stays and
// the pushes keep coming back. `sign` empty: an assumed direction.
void QuickTurns(const char* sign, int travel_ms) {
    const bool assumed = !*sign;
    TestCheckDirection(assumed);
    const int off = Count("off until the wheel is opened again");
    Drive(assumed ? "auto" : sign, 0);
    if (assumed) {
        g_speed = 0.0f;
        Run(20000);
        g_speed = 20.0f;
    }
    g_pull = 60;
    Run(12000);  // the soft start is over
    const int straight = TestOutput();
    CHECK(std::abs(straight) > 3000);
    for (int i = 0; i < 4; ++i) {
        Move(1.0f, travel_ms);
        Run(600);
        Move(0.0f, 500);
        Run(1500);
        CHECK(TestOutput() == straight);
    }
    CHECK(Count("off until the wheel is opened again") == off);
    DeviceClosing();
    TestCheckDirection(false);
}

// Held low: there, against positive steering, and no more than the cap's share of the wheel's full force (a device
// force of 32767). A tick of the ramp is 430 of it.
constexpr int kLowMost = 5899;
bool Low(int out) { return out < -1000 && out >= -kLowMost; }

// Plays on, and returns the largest change of the force from one tick to the next.
int Watch(float to, int ms) {
    const float from = g_pos;
    int last = TestOutput(), most = 0;
    for (int t = 4; t <= ms; t += 4) {
        g_pos = from == to ? to : from + (to - from) * float(t) / float(ms);
        Step();
        most = std::max(most, std::abs(TestOutput() - last));
        last = TestOutput();
    }
    return most;
}

// Ordinary driving at full lock. With a measured direction a donut and a U-turn keep their whole force. With one set
// by hand they are held low, and a yank is with either: in no case does the force go, or jump.
void DonutUTurnYank(const char* sign) {
    const bool measured = std::string(sign) == "auto";
    const int off = Count("off until the wheel is opened again");
    Drive(sign, 60);
    Run(12000);
    const int straight = TestOutput();
    CHECK(straight < -3000);
    const auto at_lock = [&](float speed, int travel, int held) {
        g_speed = speed;
        int most = Watch(1.0f, travel);
        most = std::max(most, Watch(1.0f, held));
        CHECK(measured && travel > 1000 ? TestOutput() == straight : Low(TestOutput()));
        g_speed = 20.0f;
        most = std::max(most, Watch(0.0f, 500));
        most = std::max(most, Watch(0.0f, 1500));
        CHECK(most < 600 && TestOutput() == straight);
    };
    at_lock(6.0f, 1500, 6000);   // a donut
    at_lock(10.0f, 1200, 3000);  // a U-turn
    g_speed = 20.0f;
    int most = Watch(1.0f, 250);  // a yank
    most = std::max(most, Watch(1.0f, 800));
    CHECK(Low(TestOutput()));
    most = std::max(most, Watch(0.0f, 500));
    most = std::max(most, Watch(0.0f, 1500));
    CHECK(most < 600 && TestOutput() == straight);
    CHECK(Count("off until the wheel is opened again") == off);
    DeviceClosing();
}

// The direction is the wrong way round, so the wheel runs off by itself: held low soon after it is at the stop, whether
// it ran there fast at speed or crept there.
void RealRunaway() {
    for (const bool fast : {true, false}) {
        Drive("inverted", 60);
        Run(12000);
        g_speed = fast ? 20.0f : 5.0f;
        Move(1.0f, fast ? 500 : 2000);
        Run(fast ? 500 : 1350);
        CHECK(std::abs(TestOutput()) <= kLowMost);
        Run(3000);
        CHECK(std::abs(TestOutput()) <= kLowMost);
        g_speed = 20.0f;
        DeviceClosing();
    }
}

// The wheel walks to the stop and stays, slowly or losing speed on the way: the push is held low, and comes back with
// the wheel. It never counts towards staying off.
void SlowRunaway(float speed_at_lock) {
    const int off = Count("off until the wheel is opened again");
    Drive("normal", 60);
    Run(12000);
    for (int i = 0; i < 8; ++i) {
        Move(0.5f, 1500);
        g_speed = speed_at_lock;
        Move(1.0f, 1500);
        Run(1500);
        CHECK(Low(TestOutput()));
        g_speed = 20.0f;
        Move(0.0f, 500);
        Run(1500);
        CHECK(TestOutput() < -3000);
    }
    CHECK(Count("off until the wheel is opened again") == off);
    DeviceClosing();
}

// A hold early on does not use up the soft start: the force comes back as strong as it had got, not full.
void HoldPausesSoftStart() {
    Drive("normal", 60);
    Run(4000);
    Move(1.0f, 500);
    Run(9000);
    CHECK(Low(TestOutput()));
    Move(0.0f, 500);
    Run(1500);
    CHECK(TestOutput() < -3000 && TestOutput() > -11000);  // full is about -13800
    DeviceClosing();
}

// Runaway after runaway with a direction that was set by hand: off in the end, said once, never turned round.
void OffAfterMany() {
    const int off = Count("off until the wheel is opened again");
    Drive("normal", 60);
    Run(12000);
    for (int i = 0; i < 9; ++i) {
        Move(1.0f, 500);
        Run(600);
        CHECK(Low(TestOutput()) || TestOutput() == 0);
        Move(0.0f, 500);
        Run(1500);
        CHECK(TestOutput() <= 0);
    }
    CHECK(Count("off until the wheel is opened again") == off + 1);
    CHECK(TestOutput() == 0 && LastReport() == Report::kRunaway);
    DeviceClosing();
}

// A start with the emergency stop saved on begins with it off. Switched on in the running game it holds. Force
// feedback switched off or at strength 0 is the player's choice: it stays, and the start says so.
void EmergencyStopForThisRunOnly() {
    settings::wheel_ffb_panic.Set(true);
    GameStarted();
    CHECK(!settings::wheel_ffb_panic.Get() && Count("was left on") == 1 && Count("gets no force") == 0);
    Drive("normal", 60);
    Run(3000);
    CHECK(std::abs(TestOutput()) > 500);
    const int stops = Count("EMERGENCY STOP");
    settings::wheel_ffb_panic.Set(true);
    Run(100);
    CHECK(Count("EMERGENCY STOP") == stops + 1 && TestOutput() == 0);
    settings::wheel_ffb_panic.Set(false);  // off again is not enough while the game runs
    Run(500);
    CHECK(TestOutput() == 0);
    DeviceClosing();

    settings::wheel_ffb.Set(false);
    settings::wheel_ffb_strength.Set(0);
    GameStarted();
    CHECK(!settings::wheel_ffb.Get() && settings::wheel_ffb_strength.Get() == 0);
    CHECK(Count("switched off (wheel_ffb)") == 1 && Count("wheel_ffb_strength is 0") == 1);
    settings::wheel_ffb.Set(true);
    settings::wheel_ffb_strength.Set(70);
}

}  // namespace

int main() {
    SignTakenLive();
    SoftAndOnlyDriven();
    NoDirectionStillPlays();
    for (const int travel : {600, 1500}) {
        for (const char* sign : {"normal", "inverted", ""}) QuickTurns(sign, travel);
    }
    DonutUTurnYank("auto");
    DonutUTurnYank("normal");
    RealRunaway();
    SlowRunaway(20.0f);
    SlowRunaway(8.0f);
    HoldPausesSoftStart();
    OffAfterMany();
    EmergencyStopForThisRunOnly();
    if (g_failed) {
        std::printf("%d check(s) failed\n", g_failed);
        return 1;
    }
    std::printf("wheel_ffb_engine_test: passed\n");
    return 0;
}
