#include "archive_read.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#include <winioctl.h>
#elif defined(__linux__) && !defined(__ANDROID__)
#include <linux/ioprio.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#endif

namespace larecomp::archive {
namespace {

// If either the drive type or idle I/O priority is unavailable, leave all reads to the game.
bool BackgroundDisk(const std::filesystem::path& path) {
#if defined(_WIN32)
    if (!SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN)) return false;
    wchar_t mount[MAX_PATH], volume[MAX_PATH];
    if (!GetVolumePathNameW(path.c_str(), mount, MAX_PATH) ||
        !GetVolumeNameForVolumeMountPointW(mount, volume, MAX_PATH)) return false;
    std::wstring device(volume);
    if (device.empty() || device.back() != L'\\') return false;
    device.pop_back();
    HANDLE handle = CreateFileW(device.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_EXISTING, 0, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceSeekPenaltyProperty;
    DEVICE_SEEK_PENALTY_DESCRIPTOR answer{};
    DWORD returned = 0;
    const bool ok = DeviceIoControl(handle, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
                                    &answer, sizeof(answer), &returned, nullptr);
    CloseHandle(handle);
    return ok && returned >= sizeof(answer) && answer.IncursSeekPenalty;
#elif defined(__linux__) && !defined(__ANDROID__) && defined(SYS_ioprio_set)
    struct stat info{};
    if (stat(path.c_str(), &info) != 0 ||
        syscall(SYS_ioprio_set, IOPRIO_WHO_PROCESS, 0, IOPRIO_PRIO_VALUE(IOPRIO_CLASS_IDLE, 0)) != 0) return false;
    std::error_code ec;
    auto disk = std::filesystem::canonical("/sys/dev/block/" + std::to_string(major(info.st_dev)) +
                                            ":" + std::to_string(minor(info.st_dev)), ec);
    if (ec) return false;
    if (std::filesystem::exists(disk / "partition", ec)) disk = disk.parent_path();
    return std::ifstream(disk / "queue/rotational").get() == '1';
#else
    (void)path;
    return false;
#endif
}

void ReadAhead(std::stop_token stop, std::filesystem::path path) try {
    if (path.empty()) return;
    const bool slow = BackgroundDisk(path);
    if (!slow) return;
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) return;
    std::ifstream file(path, std::ios::binary);
    if (!file) return;
    auto buffer = std::make_unique_for_overwrite<char[]>(kBlock);
    Warm(slow, size, memline::Read, [&] { return stop.stop_requested(); },
         [] { std::this_thread::sleep_for(std::chrono::milliseconds(10)); },
         [&](unsigned count) { return static_cast<bool>(file.read(buffer.get(), count)); });
} catch (...) {
    // Warming is optional, including on machines too short of memory for the buffer.
}

}  // namespace
}  // namespace larecomp::archive

// The guest's cache manager copies the city to a writable disc partition.
// Our game drive already has the file. A slow drive can warm the OS cache
// once per process without keeping a private copy or changing the mount.
bool MCLA_UseGameArchive() {
    try {
        static std::jthread reader(larecomp::archive::ReadAhead, larecomp::archive::GameArchive());
    } catch (...) {
        // The game still has its ordinary file reads if the thread cannot start.
    }
    return true;
}
