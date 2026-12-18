// Standalone: clang++ -std=c++20 durable_file_test.cpp -o durable_file_test
#define LARECOMP_DURABLE_FILE_TEST
#include "durable_file.h"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>

namespace fs = std::filesystem;

static std::string Read(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}

int main() {
  int failures = 0;
  auto check = [&](bool ok, const char* name) {
    if (!ok) { std::printf("FAIL: %s\n", name); ++failures; }
  };
  const fs::path dir = fs::temp_directory_path() /
      ("larecomp_durable_file_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(dir);
  const fs::path path = dir / "data";
  using larecomp::online::DurableWrite;
  check(DurableWrite(path, "first", true), "first write");
  check(DurableWrite(path, "second", true), "replacement write");
  check(Read(path) == "second" && Read(dir / "data.bak") == "first", "backup contains previous version");
  fs::create_directory(dir / "data.bak.tmp");
  check(!DurableWrite(path, "third", true) && Read(path) == "second" && Read(dir / "data.bak") == "first",
        "backup failure leaves both versions intact");
  fs::remove(dir / "data.bak.tmp");
  fs::create_directory(dir / "data.tmp");
  check(!DurableWrite(path, "third", true) && Read(path) == "second" && Read(dir / "data.bak") == "first",
        "temporary write failure leaves both versions intact");
  fs::remove(dir / "data.tmp");
  larecomp::online::durable_detail::fail_directory_sync_after = 2;
  check(!DurableWrite(path, "third", true) && Read(path) == "second" && Read(dir / "data.bak") == "second",
        "failed directory flush restores the previous file");
#ifndef _WIN32
  struct stat primary{}, backup{};
  check(stat(path.c_str(), &primary) == 0 && stat((dir / "data.bak").c_str(), &backup) == 0 &&
            (primary.st_mode & 0777) == 0600 && (backup.st_mode & 0777) == 0600,
        "private file and backup are owner-only");
#endif
  fs::remove_all(dir);
  std::printf("durable file: %d failure(s)\n", failures);
  return failures ? 1 : 0;
}
