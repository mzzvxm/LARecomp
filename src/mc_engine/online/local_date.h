#pragma once
//
// A stored or received unix time as text in the PC's local time. The times come
// from the friends list file and from the identity server, so any value can turn
// up: one the C library cannot convert must not reach strftime.
//

#include <cstdint>
#include <ctime>
#include <string>

namespace larecomp::online {

// `format` is a strftime format. Empty when the time is not usable (zero or
// negative, past the year 9999, or refused by the C library).
inline std::string LocalDate(int64_t unix_time, const char* format) {
    if (unix_time <= 0) return {};
    const std::time_t t = static_cast<std::time_t>(unix_time);
    if (static_cast<int64_t>(t) != unix_time) return {};
    std::tm local{};
#if defined(_WIN32)
    if (localtime_s(&local, &t) != 0) return {};
#else
    if (!localtime_r(&t, &local)) return {};
#endif
    if (local.tm_year > 9999 - 1900) return {};
    char text[64];
    // strftime leaves the buffer undefined when it returns 0.
    const std::size_t size = std::strftime(text, sizeof(text), format, &local);
    return std::string(text, size);
}

}  // namespace larecomp::online
