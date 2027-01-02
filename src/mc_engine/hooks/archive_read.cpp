#include "archive_read.h"

#include <mutex>

#include <cstdlib>
#include <cstdio>
#include <vector>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#include <winioctl.h>
#elif defined(__linux__) && !defined(__ANDROID__) && __has_include(<linux/ioprio.h>)
#include <linux/ioprio.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#endif

namespace larecomp::archive {
namespace {
std::atomic<bool> stopping{false};
// Only Loaded touches the game. Never hold this lock across file access.
std::mutex& StateLock() {
    static auto* lock = new std::mutex;
    return *lock;
}

bool Ready() {
    std::lock_guard lock(StateLock());
    return stopping || Loaded();
}
bool Stopping() { return stopping.load(); }
}

void StopReadAhead() {
    std::lock_guard lock(StateLock());
    stopping = true;
}

namespace {

bool BackgroundDisk(const std::filesystem::path& path, bool simulate) {
#ifdef LARECOMP_ARCHIVE_TEST
    return TestDisk();
#elif defined(_WIN32)
    std::vector<wchar_t> mount(32768);
    wchar_t volume[64];
    if (!GetVolumePathNameW(path.c_str(), mount.data(), static_cast<DWORD>(mount.size())) ||
        GetDriveTypeW(mount.data()) != DRIVE_FIXED ||
        !GetVolumeNameForVolumeMountPointW(mount.data(), volume, 64)) return false;
    std::wstring device(volume);
    if (device.empty() || device.back() != L'\\') return false;
    device.pop_back();
    HANDLE handle = CreateFileW(device.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_EXISTING, 0, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    STORAGE_PROPERTY_QUERY query{};
    DWORD returned = 0;
    STORAGE_DEVICE_DESCRIPTOR disk{};
    query.PropertyId = StorageDeviceProperty;
    const bool fixed = DeviceIoControl(handle, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
                                       &disk, sizeof(disk), &returned, nullptr) &&
                       returned >= sizeof(disk) && !disk.RemovableMedia && disk.BusType != BusTypeUsb;
    query.PropertyId = StorageDeviceSeekPenaltyProperty;
    DEVICE_SEEK_PENALTY_DESCRIPTOR answer{};
    const bool ok = DeviceIoControl(handle, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
                                    &answer, sizeof(answer), &returned, nullptr);
    CloseHandle(handle);
    return fixed && ok && returned >= sizeof(answer) && (answer.IncursSeekPenalty || simulate);
#elif defined(__linux__) && !defined(__ANDROID__) && defined(SYS_ioprio_set)
    struct stat info{};
    if (stat(path.c_str(), &info) != 0 ||
        syscall(SYS_ioprio_set, IOPRIO_WHO_PROCESS, 0, IOPRIO_PRIO_VALUE(IOPRIO_CLASS_IDLE, 0)) != 0) return false;
    std::error_code ec;
    auto disk = std::filesystem::canonical("/sys/dev/block/" + std::to_string(major(info.st_dev)) +
                                            ":" + std::to_string(minor(info.st_dev)), ec);
    if (ec) return false;
    if (std::filesystem::exists(disk / "partition", ec)) disk = disk.parent_path();
    return !ec && disk.string().find("/usb") == std::string::npos &&
           std::ifstream(disk / "removable").get() == '0' &&
           (std::ifstream(disk / "queue/rotational").get() == '1' || simulate);
#else
    return false;
#endif
}

void Pause() {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
}

#if defined(_WIN32)
struct Input {
    HANDLE file;
    ~Input() { if (file != INVALID_HANDLE_VALUE) CloseHandle(file); }
};
#endif

void ReadAhead(std::filesystem::path path) try {
    {
        while (!Ready()) Pause();
        if (Stopping()) return;
        const auto loaded = Clock::now();
        while (!Stopping() &&
               (Clock::now() - loaded < std::chrono::milliseconds(500) || !Quiet(Clock::now()))) Pause();
    }
    if (Stopping() || path.empty()) return;
#ifdef _WIN32
    const bool simulate = GetEnvironmentVariableW(L"LARECOMP_TEST_SLOW_ARCHIVE", nullptr, 0) != 0;
#else
    const bool simulate = std::getenv("LARECOMP_TEST_SLOW_ARCHIVE") != nullptr;
#endif
    if (!BackgroundDisk(path, simulate)) return;
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || Stopping()) return;
#ifdef _WIN32
    Input input{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (input.file == INVALID_HANDLE_VALUE) return;
    // The native file information call can reject a four-byte aligned buffer.
    alignas(8) FILE_IO_PRIORITY_HINT_INFO hint{IoPriorityHintLow};
    if (!SetFileInformationByHandle(input.file, FileIoPriorityHintInfo, &hint, sizeof(hint))) return;
#else
    std::ifstream file(path, std::ios::binary);
    if (!file) return;
#endif
    auto buffer = std::make_unique_for_overwrite<char[]>(kBlock);
    bool first = true;
    Warm(true, size, memline::Read, Stopping, Pause, [&](unsigned count) {
#ifdef _WIN32
        DWORD got = 0;
        if (!ReadFile(input.file, buffer.get(), count, &got, nullptr) || got != count) return false;
#else
        if (!file.read(buffer.get(), count)) return false;
#endif
        if (Stopping()) return false;
#ifdef LARECOMP_ARCHIVE_TEST
        TestBlock(buffer.get(), count);
#endif
        if (simulate) {
            if (first) std::fprintf(stderr, "City archive test read started\n");
            first = false;
            Pause();
        }
        return true;
    });
} catch (...) {
    // A failed warm-up never changes how the game opens the archive.
}

}  // namespace
}  // namespace larecomp::archive

#ifndef REXGLUE_HAS_XEO3_TARGET
bool MCLA_UseGameArchive() {
    using namespace larecomp::archive;
    if (!Direct()) return false;
    try {
        static std::once_flag started;
        std::call_once(started, [] { std::thread(ReadAhead, GameArchive()).detach(); });
    } catch (...) {
        // Keep direct reads even when the optional worker cannot start.
    }
    return true;
}
#endif
