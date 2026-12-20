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
  {
    uint32_t first = 0, last = 0;
    check(ParseVipRange("10.20.0.2 10.20.255.254", &first, &last) && first == 0x0A140002u &&
              last == 0x0A14FFFEu,
          "parse vip_range with a space");
    check(ParseVipRange("10.20.0.2, 10.20.255.254", &first, &last) &&
              ParseVipRange("10.20.0.2-10.20.255.254", &first, &last) &&
              ParseVipRange("10.20.0.2..10.20.255.254", &first, &last),
          "parse vip_range separators");
    check(!ParseVipRange("10.20.10.2 10.20.0.2", &first, &last) &&
              !ParseVipRange("192.168.0.2 192.168.0.9", &first, &last) &&
              !ParseVipRange("10.20.0.2", &first, &last),
          "reject invalid vip_range");
    fs::remove(g_state_path);
    fs::remove(g_state_path + ".bak");
    {
      std::ofstream out(g_state_path, std::ios::binary);
      out << "next_vip " << 0x0A150002u << "\n";  // 10.21.0.2, inside 10/8 but outside the range
    }
    check(!LoadState(&loaded, &next) && !PrepareState(&loaded, &next),
          "state outside vip_range is refused");
    {
      std::ofstream out(g_state_path, std::ios::binary | std::ios::trunc);
      out << "next_vip " << 0x0A140506u << "\n";  // 10.20.5.6
    }
    check(LoadState(&loaded, &next) && loaded && next == 0x0A140506u,
          "state inside vip_range loads");
    g_vip_first = kVipFirst;
    g_vip_last = kVipLast;
  }
  fs::remove_all(dir);
  std::printf("relay state durability: %d failure(s)\n", failures);
  return failures ? 1 : 0;
}
