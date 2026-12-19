// Standalone, from this folder: clang++ -std=c++20 relay_privacy_test.cpp -o relay_privacy_test
// On Windows link ws2_32.
#include "relay_admin_key.h"
#include "../log_address.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
namespace on = larecomp::online;

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef _WIN32
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
#endif
  int failures = 0;
  auto check = [&](bool ok, const char* name) {
    if (!ok) { std::printf("FAIL: %s\n", name); ++failures; }
  };
  check(on::LogAddress("192.0.2.123:443", false) == "192.0.2.x", "mask IPv4 and port");
  check(on::LogAddress("[2001:db8:1234:5678::1]:443", false) == "2001:db8:1234::x",
        "mask IPv6 after 48 bits and omit port");
  check(on::LogAddress("2001:db8::1", false) == "2001:db8:0::x", "mask compressed IPv6");
  check(on::LogAddress("192.0.2.123:443", true) == "192.0.2.123:443", "full address opt-in");
  check(on::LogAddress("bad input", false) == "[address hidden]", "hide unrecognized addresses");
  const fs::path dir = fs::temp_directory_path() /
      ("larecomp_relay_privacy_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(dir);
  const fs::path path = dir / "relay_admin.key";
  std::string first, again;
  check(on::LoadOrCreateAdminKey(path, first) && on::ValidAdminKey(first), "create valid admin key");
  check(on::LoadOrCreateAdminKey(path, again) && first == again, "reuse admin key across opens");
#ifdef _WIN32
  on::AdminSecurity api;
  HANDLE file = CreateFileW(path.c_str(), READ_CONTROL, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  PSID owner = nullptr;
  PACL acl = nullptr;
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  bool private_acl = file != INVALID_HANDLE_VALUE && api.Ready() &&
      api.get_security(file, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                       &owner, nullptr, &acl, nullptr, &descriptor) == ERROR_SUCCESS && acl && owner;
  using GetAceFn = decltype(&::GetAce);
  auto get_ace = reinterpret_cast<GetAceFn>(GetProcAddress(api.library, "GetAce"));
  void* ace = nullptr;
  private_acl = private_acl && acl->AceCount == 1 && get_ace && get_ace(acl, 0, &ace) &&
      reinterpret_cast<ACE_HEADER*>(ace)->AceType == ACCESS_ALLOWED_ACE_TYPE &&
      api.equal_sid(owner, &reinterpret_cast<ACCESS_ALLOWED_ACE*>(ace)->SidStart);
  check(private_acl, "admin key has an owner-only Windows ACL");
  if (descriptor) LocalFree(descriptor);
  if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
#else
  struct stat st{};
  check(stat(path.c_str(), &st) == 0 && (st.st_mode & 0777) == 0600 && st.st_uid == geteuid(),
        "admin key has owner-only Linux permissions");
  const fs::path link = dir / "link";
  fs::create_symlink(path, link);
  std::string ignored;
  check(!on::LoadOrCreateAdminKey(link, ignored), "refuse a symlink key file");
#endif
  {
    std::ofstream bad(path, std::ios::binary | std::ios::trunc);
    bad << "bad\n";
  }
  std::string invalid;
  fs::path temporary = path; temporary += ".tmp";
  fs::create_directory(temporary);
  check(!on::LoadOrCreateAdminKey(path, invalid), "report a failed temporary key write");
  {
    std::ifstream in(path, std::ios::binary);
    std::string text;
    std::getline(in, text);
    check(text == "bad", "failed key write keeps the original file");
  }
  fs::remove(temporary);
  check(on::LoadOrCreateAdminKey(path, invalid) && on::ValidAdminKey(invalid),
        "replace an incomplete key from an interrupted creation");
  std::string recovered;
  check(on::LoadOrCreateAdminKey(path, recovered) && recovered == invalid,
        "reuse the replaced key after restart");
  fs::remove_all(dir);
  std::printf("relay privacy: %d failure(s)\n", failures);
  return failures ? 1 : 0;
}
