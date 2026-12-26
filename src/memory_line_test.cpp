// Host test for memory_line.h: the /proc parsing, the wording and when a line is due (no game, no SDK).
// Build: cmake --build <dir> --target larecomp_memory_line_test, then run it (exit 0 = passed).

#include <cstdio>

#include "memory_line.h"

using namespace larecomp::memline;
using std::chrono::seconds;

static int failures = 0;
#define CHECK(x)                                          \
  do {                                                    \
    if (!(x)) {                                           \
      std::printf("FAIL line %d: %s\n", __LINE__, #x);    \
      ++failures;                                         \
    }                                                     \
  } while (0)

static constexpr uint64_t kMiB = 1ull << 20;
static constexpr uint64_t kGiB = 1ull << 30;

int main() {
  // Made-up /proc/self/status. VmRSS is not the only line with "Rss" in it.
  Reading r;
  ParseStatus("Name:\tlarecomp\nVmPeak:\t 99999999 kB\nVmHWM:\t 4096000 kB\nVmRSS:\t 2048000 kB\nRssAnon:\t 1024000 kB\n"
              "RssFile:\t 1 kB\nRssShmem:\t  512000 kB\nVmSwap:\t       0 kB\nThreads:\t40\n",
              r);
  CHECK(r.resident == 2000 * kMiB);
  CHECK(r.peak_resident == 4000 * kMiB);
  CHECK(r.anonymous == 1000 * kMiB);
  CHECK(r.shared == 500 * kMiB);
  CHECK(r.swapped == 0u);
  CHECK(!r.committed);

  ParseMeminfo("MemTotal:        9100288 kB\nMemFree:          100 kB\nMemAvailable:    2048000 kB\nSwapCached:        7 kB\n"
               "SwapTotal:       8192000 kB\nSwapFree:        4096000 kB",  // no newline at the end
               r);
  CHECK(r.ram_total == 9100288ull * 1024);
  CHECK(r.ram_available == 2000 * kMiB);
  CHECK(r.swap_total == 8000 * kMiB);
  CHECK(r.swap_free == 4000 * kMiB);

  // Missing fields stay missing; a field that is not a number is missing too; a longer key is not the key.
  Reading partial;
  ParseStatus("VmRSS:\t 1024 kB\nVmSwap:\t unknown\n", partial);
  ParseMeminfo("MemTotalHuge: 5 kB\nMemAvailable:", partial);
  CHECK(partial.resident == kMiB);
  CHECK(!partial.peak_resident && !partial.swapped && !partial.ram_total && !partial.ram_available && !partial.swap_free);
  CHECK(Format(partial) == "this process 1 MiB resident; PC unknown");
  Reading nothing;
  ParseStatus("", nothing);
  ParseMeminfo("", nothing);
  CHECK(nothing.empty() && !partial.empty());

  CHECK(Format(r) ==
        "this process 2000 MiB resident, 4000 MiB resident at the peak, 0 MiB swapped, 1000 MiB of it private, 500 MiB of it "
        "shared; PC 2000 of 8887 MiB of RAM available, 4000 of 8000 MiB of swap free");
  r.group_limit = 6 * kGiB;
  CHECK(Format(r).ends_with("; control group limit 6144 MiB (? MiB used)"));
  Reading windows;
  windows.committed = 3 * kMiB;
  windows.ram_total = 10 * kMiB;
  windows.commit_free = 4 * kMiB;
  windows.commit_total = 20 * kMiB;
  CHECK(Format(windows) == "this process 3 MiB committed; PC ? of 10 MiB of RAM available, 4 of 20 MiB of commit free");

  CHECK(CgroupPath("0::/user.slice/app.scope\n") == "/user.slice/app.scope");
  CHECK(CgroupPath("12:memory:/docker/x\n0::/y\n") == "/y");
  CHECK(CgroupPath("12:memory:/docker/x\n").empty());
  CHECK(CgroupPath("").empty());
  CHECK(CgroupParent("/a/b") == "/a");
  CHECK(CgroupParent("/a") == "/");
  CHECK(CgroupParent("/").empty());
  CHECK(CgroupValue("6442450944\n") == 6 * kGiB);
  CHECK(!CgroupValue("max\n"));
  CHECK(!CgroupValue(""));

  CHECK(Footprint(partial) == kMiB);
  CHECK(Footprint(windows) == 3 * kMiB);
  Reading swapped;
  swapped.resident = kGiB;
  swapped.swapped = 2 * kGiB;
  CHECK(Footprint(swapped) == 3 * kGiB);  // pushed out to swap is still held

  auto is = [](const char* got, const char* want) { return got && std::string_view(got) == want; };
  Schedule s;
  CHECK(is(s.Due(seconds(10), 2 * kGiB, false, false), "start"));
  CHECK(!s.Due(seconds(11), 3 * kGiB - 1, false, false));
  CHECK(is(s.Due(seconds(12), 3 * kGiB, false, false), "grew by 1 GiB"));
  CHECK(!s.Due(seconds(13), 3 * kGiB, false, false));
  CHECK(is(s.Due(seconds(14), 3 * kGiB, true, false), "career loaded"));
  CHECK(is(s.Due(seconds(15), 3 * kGiB, true, true), "garage opened"));
  CHECK(!s.Due(seconds(16), 3 * kGiB, true, true));
  CHECK(is(s.Due(seconds(17), 3 * kGiB, true, false), "garage closed"));
  CHECK(!s.Due(seconds(316), 3 * kGiB, true, false));
  CHECK(is(s.Due(seconds(317), 3 * kGiB, true, false), "every 5 minutes"));
  CHECK(!s.Due(seconds(318), 1 * kGiB, false, false));  // back to the title and into the world again: said once
  CHECK(!s.Due(seconds(319), 1 * kGiB, true, false));
  CHECK(!s.Due(seconds(320), 4 * kGiB - 1, true, false));  // growth is counted from the last line, not from a dip
  CHECK(is(s.Due(seconds(321), 4 * kGiB, true, false), "grew by 1 GiB"));

  std::printf(failures ? "memory_line_test: %d FAILED\n" : "memory_line_test: passed\n", failures);
  return failures ? 1 : 0;
}
