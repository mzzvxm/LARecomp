// read_retry.h against a model of the game's read loop and frame hand-over. The model follows the game's code as read, so it
// checks the rule, not the game.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <future>
#include <thread>
#include <system_error>

#include "mc_engine/hooks/read_retry.h"

#include <fstream>
#include <thread>
#include "os/worker_lifecycle.h"

bool MCLA_UseGameArchive();

static int requests = 0;
static bool direct = false;
static std::atomic<bool> loaded{}, probed{}, blocked{}, release_io{}, done{};
static std::string observed;
static std::filesystem::path fixture;
bool larecomp::archive::Direct() { return direct; }
bool larecomp::archive::Loaded() { return loaded; }
bool larecomp::archive::TestDisk() { probed = true; return true; }
void larecomp::archive::TestBlock(const char* bytes, unsigned count) {
    observed.append(bytes, count);
    if (count == 17) {
        blocked = true;
        while (!release_io) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        done = true;
    }
}
std::filesystem::path larecomp::archive::GameArchive() {
    if (++requests == 1) throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
    return fixture;
}
larecomp::memline::Reading larecomp::memline::Read() {
    Reading r;
    r.ram_available = 4ull << 30;
    return r;
}

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
    if (ok) return;
    ++g_failed;
    std::printf("FAIL: %s\n", what);
}

// The game's loop (sub_821C4F98): a failed try sets the flag and is repeated.
int GameRead(uint8_t& flag, int failures) {
    int tries = 1;
    while (failures-- > 0) {
        flag = 1;
        ++tries;
    }
    return tries;
}

// The game thread gets its frame back only when the render thread reports it done, which it does while the flag is clear.
bool FrameComesBack(uint8_t flag) { return flag == 0; }

// Hold the first open between choosing a slot and publishing it. Without
// exclusion the second open takes that same slot and loses it on close.
void CheckPackfileSlots(bool guarded) {
    using namespace std::chrono_literals;
    auto run = [guarded](auto change) {
        if (guarded) larecomp::archive::ChangePackfileSlots(change);
        else change();
    };
    std::atomic<int> slots[2]{};
    std::promise<void> chosen, competing, published;
    auto other_ready = competing.get_future();
    auto other_done = published.get_future();
    int second = -1;
    std::thread other([&] {
        chosen.get_future().wait();
        competing.set_value();
        run([&] {
            second = slots[0] ? 1 : 0;
            slots[second] = 2;
        });
        published.set_value();
    });
    run([&] {
        chosen.set_value();
        other_ready.wait();
        other_done.wait_for(guarded ? 100ms : 2s);
        slots[0] = 1;
    });
    other.join();
    run([&] { slots[0] = 0; });
    Check(guarded ? second == 1 && slots[second] == 2 : second == 0 && !slots[second],
          guarded ? "closing the first file leaves the second readable" : "overlapping opens can lose a file");
}

void CheckArchive() {
    using namespace larecomp;
    using namespace larecomp::archive;
    using namespace std::chrono_literals;
    Check(!MCLA_UseGameArchive() && !requests, "copy mode starts no worker");
    direct = true;
    fixture = std::filesystem::temp_directory_path() /
              ("city-test-" + std::to_string(Clock::now().time_since_epoch().count()));
    const std::string expected = std::string(kBlock, 'a') + std::string(17, 'b');
    std::ofstream(fixture, std::ios::binary) << expected;
    Check(MCLA_UseGameArchive(), "failed read-ahead setup still skips the disc cache");
    Check(MCLA_UseGameArchive() && MCLA_UseGameArchive() && requests == 2,
          "a retry starts one reader and every mount keeps the game archive");

    constexpr uint64_t gib = 1ull << 30;
    memline::Reading ram;
    Check(!HasRoom(ram, gib), "unknown free memory");
    ram.ram_available = 4 * gib;
    Check(HasRoom(ram, 2 * gib) && !HasRoom(ram, 2 * gib + 1), "leave room for the city to load");
    ram.group_limit = 4 * gib;
    Check(!HasRoom(ram, gib), "container use unknown");
    memline::AccountGroup(ram, 4 * gib, 4 * gib + 1, 0);
    Check(!HasRoom(ram, gib), "over the container limit");
    ram.group_available.reset();
    memline::AccountGroup(ram, 4 * gib, 2 * gib, 0);
    Check(!HasRoom(ram, gib), "container tighter than host");
    ram.group_available.reset();
    memline::AccountGroup(ram, 4 * gib, 2 * gib, gib);
    Check(HasRoom(ram, gib), "inactive group file pages can be reclaimed");
    memline::AccountGroup(ram, 8 * gib, 6 * gib, 0);
    Check(!HasRoom(ram, gib), "a larger parent can have less room");
    ram.group_limit.reset();
    ram.group_available.reset();

    bool stop = false;
    int pauses = 0;
    uint64_t total = 0;
    auto run = [&](bool slow, uint64_t size) {
        Warm(slow, size, [&] { return ram; }, [&] { return stop; },
             [&] { ++pauses; stop = true; }, [&](unsigned n) { total += n; return true; });
    };
    run(false, gib);
    Check(!total, "no extra reads on an SSD");
    uint8_t flag = 0;
    readretry::ReadAndRelease(flag, [&] {
        readretry::ReadAndRelease(flag, [&] { Check(readers == 2, "both foreground reads count"); });
        run(true, kBlock);
    });
    Check(pauses == 1 && !total && readers == 0, "wait for the last reader and allow shutdown while waiting");
    run(true, kBlock);
    Check(!total, "shutdown before the first read");
    stop = false;
    const auto now = Clock::now();
    last_read = now.time_since_epoch().count();
    Check(!Quiet(now + 499ms) && Quiet(now + 500ms), "half a second after a read");
    last_read = 0;
    ram.ram_available = 3 * gib - 1;
    run(true, gib);
    Check(total == 0, "check the whole file before the first block");
    ram.ram_available = 4 * gib;
    int waited = 0, blocks = 0;
    Warm(true, 2 * kBlock, [&] { return ram; }, [&] { return waited > 1; },
         [&] { ++waited; readers = 0; }, [&](unsigned) {
             if (++blocks == 1) readers = 1;
             return true;
         });
    Check(waited == 1 && blocks == 2, "pause between blocks and resume");
    readers = 0;
    run(true, 2 * kBlock + 17);
    Check(total == 2 * kBlock + 17, "read through the short last block exactly once");
    int calls = 0;
    Warm(true, gib, [&] { return ram; }, [] { return false; }, [] {}, [&](unsigned) { ++calls; return false; });
    Check(calls == 1, "no retries after a failed background read");
    total = 0;
    Warm(true, gib, [&] { return ram; }, [] { return false; }, [] {}, [&](unsigned n) {
        total += n;
        ram.ram_available = 3 * gib - 1;
        return true;
    });
    Check(total == (16u << 20), "stop at the next memory check if another program needs the space");

    std::this_thread::sleep_for(550ms);
    Check(!probed, "no drive access before career");
    loaded = true;
    std::this_thread::sleep_for(300ms);
    { ForegroundRead read; }
    std::this_thread::sleep_for(300ms);
    Check(!probed, "a fresh read postpones the first probe");
    auto wait = [](const std::atomic<bool>& flag) {
        const auto until = Clock::now() + 2s;
        while (!flag && Clock::now() < until) std::this_thread::sleep_for(10ms);
        return flag.load();
    };
    Check(wait(blocked) && probed && observed == expected, "worker probes disk and reads through the tail");
    os::RequestWorkerShutdown();
    const auto start = Clock::now();
    os::WaitForWorkers(1s);
    Check(Clock::now() - start < 500ms, "shutdown abandons a hung read");
    release_io = true;
    if (blocked) Check(wait(done), "release the test read");
    std::filesystem::remove(fixture);
}

}  // namespace

int main() {
    for (int success : {1, 2, 3, 4}) {
        uint32_t stream = 10;
        int opens = 0, closes = 0, parses = 0;
        const auto doc = larecomp::readretry::RetryDocument(stream,
            [&](uint32_t s) { Check(s == 10u + closes++, "close each failed stream once"); },
            [&](int attempt) {
                Check(attempt == ++opens && closes == opens, "close before reopening");
                return 10u + opens;
            },
            [&](uint32_t s) {
                Check(s == 10u + ++parses, "parse the replacement stream");
                return parses == success ? 42u : 0u;
            });
        Check(doc == (success <= 3 ? 42u : 0u) && parses == std::min(success, 3) &&
              opens == parses && stream == 10u + opens, "stop at success or three retries, keep final stream");
    }
    uint32_t missing = 7;
    int closed = 0, opened = 0;
    Check(!larecomp::readretry::RetryDocument(missing, [&](uint32_t) { ++closed; },
          [&](int) { ++opened; return 0u; }, [](uint32_t) { Check(false, "never parse a failed open"); return 1u; })
          && closed == 1 && opened == 3 && !missing, "a failed reopen leaves no dangling stream");
    CheckPackfileSlots(false);
    CheckPackfileSlots(true);
    CheckArchive();
    using larecomp::readretry::ReadAndRelease;

    uint8_t flag = 0;
    int tries = 0;
    Check(!ReadAndRelease(flag, [&] { tries = GameRead(flag, 0); }), "a read that works is not reported");
    Check(tries == 1 && flag == 0, "a read that works is left alone");

    GameRead(flag, 1);
    Check(!FrameComesBack(flag), "without the release one failed try stops the frames for good");

    flag = 0;
    Check(ReadAndRelease(flag, [&] { tries = GameRead(flag, 3); }), "a read that failed first is reported");
    Check(tries == 4, "the game's own retries all ran");
    Check(flag == 0 && FrameComesBack(flag), "the frames come back after it");

    bool during = false;
    ReadAndRelease(flag, [&] {
        GameRead(flag, 1);
        during = flag == 1;
    });
    Check(during, "the flag is the game's while the read is still being repeated");

    if (g_failed == 0) std::printf("read_retry_test: passed\n");
    return g_failed == 0 ? 0 : 1;
}
