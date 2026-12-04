#include "title_memory.h"

#include <cstdio>
#include <string_view>

namespace {
int failures = 0;

void Check(bool condition, const char* description) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", description);
    ++failures;
  }
}
}  // namespace

int main() {
  using namespace larecomp::title_memory;
  GrowthLog growth;
  Check(!growth.Due(1000, false), "waits for the world");
  Check(growth.Due(1000, true), "logs the first world sample");
  Check(!growth.Due(1511, true), "below the 2 MiB step");
  Check(!growth.Due(0, false), "a drop logs nothing");
  Check(!growth.Due(1400, true), "a drop does not move the baseline");
  Check(growth.Due(1512, false), "logs 2 MiB growth even while the world is loading");
  Check(!growth.Due(2023, true), "the step uses the last line");
  Check(growth.Due(2024, true), "logs another full step");

  PublishedSample published;
  char buffer[192];
  larecomp::crash::Text text(buffer, sizeof(buffer));
  const auto matches = [&](std::string_view expected) {
    return !text.truncated() && std::string_view(text.data(), text.size()) == expected;
  };
  AppendSample(text, published.Load());
  Check(matches("Title memory (sampled): unavailable"), "handles an early crash");
  text.Clear();
  published.Store({122918, 122880, 122931, true});
  AppendSample(text, published.Load());
  Check(matches("Title memory (sampled): 480.1 MiB used / 480.0 MiB cap, peak 480.2 MiB"),
        "formats and rounds the published numbers");
  text.Clear();
  AppendSample(text, {0, 0, 0, true});
  Check(matches("Title memory (sampled): 0.0 MiB used / uncapped, peak 0.0 MiB"),
        "a sample of zero pages is still a sample");
  text.Clear();
  AppendSample(text, {256, 0, 384, true});
  Check(matches("Title memory (sampled): 1.0 MiB used / uncapped, peak 1.5 MiB"), "zero budget means uncapped");
  if (!failures) std::puts("title_memory_test: PASS");
  return failures ? 1 : 0;
}
