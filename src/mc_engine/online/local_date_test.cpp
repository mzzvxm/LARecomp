// Dates shown from the friends list and the identity server: a time the C library cannot convert gives an empty text.
//
// Build: cmake --build <build dir> --target larecomp_local_date_test, then run it (exit 0 = passed).
#include <cstdio>
#include <limits>

#include "local_date.h"

namespace {

int g_failures = 0;

void Check(bool ok, const char* what) {
    if (ok) return;
    std::printf("FAIL: %s\n", what);
    ++g_failures;
}

}  // namespace

int main() {
    using larecomp::online::LocalDate;
    // Midday, so no time zone moves the year.
    Check(LocalDate(1750161600, "%Y") == "2025", "an ordinary time is formatted");
    Check(LocalDate(1750161600, "%Y-%m-%d %H:%M").size() == 16, "date and time");
    Check(LocalDate(0, "%Y").empty(), "no time");
    Check(LocalDate(-1, "%Y").empty(), "before 1970");
    Check(LocalDate(std::numeric_limits<int64_t>::min(), "%Y").empty(), "the smallest value");
    Check(LocalDate(std::numeric_limits<int64_t>::max(), "%Y").empty(), "the largest value");
    Check(LocalDate(400000000000LL, "%Y").empty(), "past the year 9999");
    std::printf("local date: %d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
