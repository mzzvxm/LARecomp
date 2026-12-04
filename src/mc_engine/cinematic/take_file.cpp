#include "take_file.h"

#if defined(_WIN32)
#include <algorithm>
#include <thread>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#endif

namespace mc::cinematic::capture {

std::error_code ReplaceTakeFile(const std::filesystem::path& temporary, const std::filesystem::path& destination) {
#if defined(_WIN32)
    using Clock = std::chrono::steady_clock;
    constexpr auto retry_interval = std::chrono::milliseconds(10);
    const auto deadline = Clock::now() + kTakeFileRetryWindow;
    std::error_code ec;
    do {
        if (MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING)) return {};
        const DWORD error = GetLastError();
        ec.assign(static_cast<int>(error), std::system_category());
        // An open reader can deny delete sharing. Never remove the destination to get around it.
        if (error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION) return ec;
        std::this_thread::sleep_until(std::min(deadline, Clock::now() + retry_interval));
    } while (Clock::now() < deadline);
    return ec;
#else
    std::error_code ec;
    std::filesystem::rename(temporary, destination, ec);
    return ec;
#endif
}

}  // namespace mc::cinematic::capture
