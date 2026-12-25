// The name cache with a made-up name server that is slow. No network.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "name_cache.h"

namespace {

using larecomp::online::NameCache;
using std::chrono::milliseconds;
using Clock = std::chrono::steady_clock;

int g_checks = 0, g_failed = 0;

void Check(bool ok, const char* what) {
    ++g_checks;
    if (ok) return;
    ++g_failed;
    std::printf("FAIL: %s\n", what);
}

long long Since(Clock::time_point start) {
    return std::chrono::duration_cast<milliseconds>(Clock::now() - start).count();
}

void ASlowNameServer() {
    static std::atomic<int> asked{0};
    static std::atomic<bool> on_caller{false};
    const std::thread::id caller = std::this_thread::get_id();
    NameCache names([caller](const std::string&) {
        ++asked;
        if (std::this_thread::get_id() == caller) on_caller = true;
        std::this_thread::sleep_for(std::chrono::seconds(5));
        return std::vector<std::string>{"192.0.2.7", "192.0.2.8"};
    }, milliseconds(200));

    const Clock::time_point start = Clock::now();
    Check(names.Address("slow.example").empty(), "a name not looked up yet is not there");
    Check(Since(start) >= 150 && Since(start) < 1500, "the first caller waits the limit, not the lookup");
    const Clock::time_point again = Clock::now();
    Check(names.Address("slow.example").empty(), "and is still not there");
    Check(Since(again) < 100, "a later caller does not wait for the same lookup again");
    Check(asked == 1, "one lookup at a time for a name");

    std::this_thread::sleep_for(milliseconds(5200));
    const Clock::time_point known = Clock::now();
    Check(names.Address("slow.example") == "192.0.2.7", "the late answer is there for the next ask");
    Check(Since(known) < 100, "at once");
    Check(asked == 1 && !on_caller, "and nothing was looked up on the caller's thread");
}

void PreparedAndOld() {
    static std::atomic<int> asked{0};
    NameCache names([](const std::string&) {
        const int n = ++asked;
        if (n == 1) return std::vector<std::string>{"192.0.2.1"};
        std::this_thread::sleep_for(milliseconds(500));
        return n == 2 ? std::vector<std::string>{} : std::vector<std::string>{"192.0.2.3"};
    }, milliseconds(300), milliseconds(100));

    names.Prepare("old.example");
    std::this_thread::sleep_for(milliseconds(50));
    Check(names.Address("old.example") == "192.0.2.1" && asked == 1, "a prepared name is there for the first ask");

    std::this_thread::sleep_for(milliseconds(150));
    const Clock::time_point start = Clock::now();
    Check(names.Address("old.example") == "192.0.2.1", "an old answer is still given");
    Check(Since(start) < 100, "without waiting for the new lookup");
    std::this_thread::sleep_for(milliseconds(700));
    Check(names.Address("old.example") == "192.0.2.1", "a lookup with no answer keeps the last one");
    std::this_thread::sleep_for(milliseconds(700));
    Check(names.Address("old.example") == "192.0.2.3", "and a new address is taken");
}

void NoAddress() {
    static std::atomic<int> asked{0};
    NameCache names([](const std::string&) {
        ++asked;
        return std::vector<std::string>{};
    });
    const Clock::time_point start = Clock::now();
    Check(names.Address("gone.example").empty(), "a name without an address is not there");
    Check(Since(start) < 500, "and the answer is not waited out");
    Check(names.Address("gone.example").empty() && asked == 2, "it is asked for again");
    std::this_thread::sleep_for(milliseconds(50));
}

}  // namespace

int main() {
    ASlowNameServer();
    PreparedAndOld();
    NoAddress();
    std::printf("name cache: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
