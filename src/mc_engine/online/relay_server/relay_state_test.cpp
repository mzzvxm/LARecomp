// Standalone, from this folder: clang++ -std=c++20 -pthread relay_state_test.cpp
// ../../../../thirdparty/monocypher/monocypher.c -o relay_state_test
// On Windows link ws2_32 instead of -pthread.
#define main larecomp_relay_program_main
#include "relay_server.cpp"
#undef main

int main() {
  int failures = 0;
  auto check = [&](bool ok, const char* name) {
    if (!ok) { std::printf("FAIL: %s\n", name); ++failures; }
  };
  const fs::path dir = fs::temp_directory_path() /
      ("larecomp_relay_state_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(dir);
  g_state_path = (dir / "relay_state.txt").string();
  bool loaded = false;
  uint32_t next = 0;
  check(LoadState(&loaded, &next) && !loaded && next == kVipFirst, "new relay starts at first address");
  fs::create_directory(g_state_path + ".tmp");
  check(!PrepareState(&loaded, &next), "relay refuses startup when state cannot be saved");
  fs::remove(g_state_path + ".tmp");
  check(PrepareState(&loaded, &next) && !loaded && next == kVipFirst,
        "relay starts when its state can be saved");
  fs::remove(g_state_path);
  std::ofstream(g_state_path, std::ios::binary) << "next_vip 167772163\n";
  check(LoadState(&loaded, &next) && loaded && next == kVipFirst + 1,
        "load relay state in the existing text format");
  fs::remove(g_state_path);
  check(SaveState(kVipFirst + 1) && SaveState(kVipFirst + 2), "two state saves succeed");
  fs::create_directory(g_state_path + ".tmp");
  check(!SaveState(kVipFirst + 3), "failed relay state save reports failure");
  fs::remove(g_state_path + ".tmp");
  check(LoadState(&loaded, &next) && loaded && next == kVipFirst + 2,
        "failed relay state save leaves the previous value");
  std::ofstream(g_state_path, std::ios::trunc) << "damaged";
  check(LoadState(&loaded, &next) && loaded && next == kVipFirst + 1,
        "damaged relay state restores the backup");
  std::ofstream(g_state_path, std::ios::trunc) << "damaged";
  std::ofstream(g_state_path + ".bak", std::ios::trunc) << "damaged";
  check(!LoadState(&loaded, &next), "two damaged relay state files prevent startup");
  fs::remove_all(dir);
  std::printf("relay state durability: %d failure(s)\n", failures);
  return failures ? 1 : 0;
}
