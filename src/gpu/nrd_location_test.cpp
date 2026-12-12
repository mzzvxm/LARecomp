#include "nrd_location.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>

int main() {
  namespace fs = std::filesystem;
  using mcla::gpu::NrdLocation;
  const auto root = fs::temp_directory_path() / ("nrd-location-" + std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count()));
  const auto exe = root / "game" / "larecomp";
  const auto component = root / "build" / "nrd";
  fs::create_directories(component);
  fs::create_directories(exe.parent_path());
  const auto key_file = exe.parent_path() / "nrd-toolchain-key.txt";
  const std::string key(64, 'a');
  auto fail = [&](const char* why) { std::cerr << why << '\n'; fs::remove_all(root); return 1; };
  if (NrdLocation::Find(exe, nullptr, nullptr)) return fail("missing key must disable component");
  { std::ofstream out(key_file); out << key << '\n'; }
  auto found = NrdLocation::Find(exe, nullptr, nullptr);
  if (!found || found->directory != component || found->key != key) return fail("default install location");
  auto override = NrdLocation::Find(exe, "/test/nrd", key.c_str());
  if (!override || override->directory != fs::path("/test/nrd") || override->key != key) return fail("explicit override");
  if (NrdLocation::Find(exe, "/test/nrd", nullptr)) return fail("partial override must not use default");
  { std::ofstream out(key_file); out << "bad"; }
  if (NrdLocation::Find(exe, nullptr, nullptr)) return fail("invalid key must disable component");
  fs::remove_all(root);
  return 0;
}
