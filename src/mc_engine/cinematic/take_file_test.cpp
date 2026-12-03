#include "take_file.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>

#if defined(_WIN32)
#include <thread>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#endif

namespace {

namespace fs = std::filesystem;
using mc::cinematic::capture::ReplaceTakeFile;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr std::string_view kRunning = R"({"state":"running"})";
constexpr std::string_view kComplete = R"({"state":"complete"})";

bool Write(const fs::path& path, std::string_view text) {
    std::ofstream output(path, std::ios::binary);
    output << text;
    output.close();
    return static_cast<bool>(output);
}

std::string Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

#if defined(_WIN32)
HANDLE OpenReader(const fs::path& path) {
    // A normal Python file open shares reads and writes, but denies delete sharing.
    return CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}

bool TestSharing(const fs::path& temporary, const fs::path& record) {
    if (!Write(record, kRunning) || !Write(temporary, kComplete)) return false;
    const HANDLE reader = OpenReader(record);
    if (reader == INVALID_HANDLE_VALUE) return false;
    std::error_code ec;
    std::chrono::milliseconds elapsed;
    {
        std::jthread release([reader] {
            std::this_thread::sleep_for(150ms);
            CloseHandle(reader);
        });
        const auto start = Clock::now();
        ec = ReplaceTakeFile(temporary, record);
        elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
    }
    const bool replaced = !ec && Read(record) == kComplete && !fs::exists(temporary);
    std::cout << "Released reader: " << (replaced ? "PASS" : "FAIL") << " (" << elapsed.count() << " ms, error " << ec.value() << ")\n";

    if (!Write(record, kRunning) || !Write(temporary, kComplete)) return false;
    const HANDLE held = OpenReader(record);
    if (held == INVALID_HANDLE_VALUE) return false;
    const auto held_start = Clock::now();
    const auto held_error = ReplaceTakeFile(temporary, record);
    const auto held_elapsed = Clock::now() - held_start;
    CloseHandle(held);
    using mc::cinematic::capture::kTakeFileRetryWindow;
    // Allow for the last system call and ordinary scheduling delays.
    const bool timed_out = held_error && held_elapsed >= kTakeFileRetryWindow && held_elapsed < kTakeFileRetryWindow + 250ms &&
                           Read(record) == kRunning && Read(temporary) == kComplete;
    std::cout << "Held reader: " << (timed_out ? "PASS" : "FAIL") << " ("
              << std::chrono::duration_cast<std::chrono::milliseconds>(held_elapsed).count() << " ms, "
              << held_error.category().name() << ' ' << held_error.value() << ")\n";
    return replaced && timed_out;
}
#endif

}  // namespace

int main() {
    const auto name = "larecomp-take-file-test-" + std::to_string(Clock::now().time_since_epoch().count());
    const auto folder = fs::temp_directory_path() / name;
    if (!fs::create_directory(folder)) return 1;
    const auto record = folder / "take.json";
    const auto temporary = folder / "take.json.tmp";
    const bool replaced = Write(record, kRunning) && Write(temporary, kComplete) &&
                          !ReplaceTakeFile(temporary, record) && Read(record) == kComplete && !fs::exists(temporary);
    std::cout << "Uncontended replacement: " << (replaced ? "PASS" : "FAIL") << '\n';
    bool passed = replaced;
#if defined(_WIN32)
    passed = TestSharing(temporary, record) && passed;
#endif
    fs::remove(temporary);
    fs::remove(record);
    fs::remove(folder);
    std::cout << "Take file replacement: " << (passed ? "PASS" : "FAIL") << '\n';
    return passed ? 0 : 1;
}
