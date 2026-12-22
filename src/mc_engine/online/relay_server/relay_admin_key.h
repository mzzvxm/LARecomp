#pragma once

#include <algorithm>
#include <cstdint>
#include <cerrno>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

#include "../durable_file.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace larecomp::online {

inline bool ConstTimeEqual(const std::string& a, const std::string& b) {
  unsigned diff = static_cast<unsigned>(a.size() ^ b.size());
  const size_t n = (std::max)(a.size(), b.size());
  for (size_t i = 0; i < n; ++i)
    diff |= static_cast<unsigned>((i < a.size() ? static_cast<uint8_t>(a[i]) : 0) ^
                                  (i < b.size() ? static_cast<uint8_t>(b[i]) : 0));
  return diff == 0;
}

inline std::string LowerAscii(std::string s) {
  for (char& c : s)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return s;
}

inline bool ValidAdminKey(const std::string& key) {
  if (key.size() != 32) return false;
  for (char c : key)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  return true;
}

inline std::string NewAdminKey() {
  std::random_device random;
  constexpr char hex[] = "0123456789abcdef";
  std::string key;
  for (int i = 0; i < 16; ++i) {
    const uint8_t b = static_cast<uint8_t>(random());
    key += hex[b >> 4];
    key += hex[b & 15];
  }
  return key;
}

#ifdef _WIN32
// Resolve security APIs at runtime so the standalone server needs no extra
// linker option on either the MSVC or MinGW toolchain.
struct AdminSecurity {
  HMODULE library = LoadLibraryW(L"advapi32.dll");
  decltype(&::OpenProcessToken) open_token = nullptr;
  decltype(&::GetTokenInformation) token_info = nullptr;
  decltype(&::GetLengthSid) sid_length = nullptr;
  decltype(&::EqualSid) equal_sid = nullptr;
  decltype(&::InitializeAcl) init_acl = nullptr;
  decltype(&::AddAccessAllowedAce) add_ace = nullptr;
  decltype(&::InitializeSecurityDescriptor) init_descriptor = nullptr;
  decltype(&::SetSecurityDescriptorOwner) set_owner = nullptr;
  decltype(&::SetSecurityDescriptorDacl) set_dacl = nullptr;
  decltype(&::SetSecurityDescriptorControl) set_control = nullptr;
  decltype(&::GetSecurityInfo) get_security = nullptr;
  decltype(&::SetSecurityInfo) set_security = nullptr;
  AdminSecurity() {
    if (!library) return;
#define LAR_SECURITY_API(field, name) field = reinterpret_cast<decltype(field)>(GetProcAddress(library, name))
    LAR_SECURITY_API(open_token, "OpenProcessToken");
    LAR_SECURITY_API(token_info, "GetTokenInformation");
    LAR_SECURITY_API(sid_length, "GetLengthSid");
    LAR_SECURITY_API(equal_sid, "EqualSid");
    LAR_SECURITY_API(init_acl, "InitializeAcl");
    LAR_SECURITY_API(add_ace, "AddAccessAllowedAce");
    LAR_SECURITY_API(init_descriptor, "InitializeSecurityDescriptor");
    LAR_SECURITY_API(set_owner, "SetSecurityDescriptorOwner");
    LAR_SECURITY_API(set_dacl, "SetSecurityDescriptorDacl");
    LAR_SECURITY_API(set_control, "SetSecurityDescriptorControl");
    LAR_SECURITY_API(get_security, "GetSecurityInfo");
    LAR_SECURITY_API(set_security, "SetSecurityInfo");
#undef LAR_SECURITY_API
  }
  ~AdminSecurity() { if (library) FreeLibrary(library); }
  bool Ready() const {
    return open_token && token_info && sid_length && equal_sid && init_acl && add_ace &&
           init_descriptor && set_owner && set_dacl && set_control && get_security && set_security;
  }
};
#endif

inline bool LoadOrCreateAdminKey(const std::filesystem::path& path, std::string& key) {
  key.clear();
#ifdef _WIN32
  AdminSecurity api;
  if (!api.Ready()) return false;
  HANDLE token = nullptr;
  if (!api.open_token(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
  DWORD needed = 0;
  api.token_info(token, TokenUser, nullptr, 0, &needed);
  std::vector<uint8_t> token_data(needed);
  const bool got_user = needed && api.token_info(token, TokenUser, token_data.data(), needed, &needed);
  CloseHandle(token);
  if (!got_user) return false;
  PSID sid = reinterpret_cast<TOKEN_USER*>(token_data.data())->User.Sid;
  const DWORD acl_size = sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) - sizeof(DWORD) + api.sid_length(sid);
  std::vector<uint8_t> acl_data(acl_size);
  PACL acl = reinterpret_cast<PACL>(acl_data.data());
  SECURITY_DESCRIPTOR descriptor;
  if (!api.init_acl(acl, acl_size, ACL_REVISION) ||
      !api.add_ace(acl, ACL_REVISION, FILE_ALL_ACCESS, sid) ||
      !api.init_descriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) ||
      !api.set_owner(&descriptor, sid, FALSE) || !api.set_dacl(&descriptor, TRUE, acl, FALSE) ||
      !api.set_control(&descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED)) return false;
  SECURITY_ATTRIBUTES attrs{sizeof(attrs), &descriptor, FALSE};
  HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE | READ_CONTROL | WRITE_DAC,
                            0, &attrs, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  bool created = file != INVALID_HANDLE_VALUE;
  if (!created && (GetLastError() == ERROR_FILE_EXISTS || GetLastError() == ERROR_ALREADY_EXISTS))
    file = CreateFileW(path.c_str(), GENERIC_READ | READ_CONTROL | WRITE_DAC, 0, nullptr, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  auto protect = [&](HANDLE handle) {
    FILE_ATTRIBUTE_TAG_INFO info{};
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR existing = nullptr;
    const bool ok = GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &info, sizeof(info)) &&
              !(info.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
              api.get_security(handle, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr, nullptr,
                               nullptr, &existing) == ERROR_SUCCESS && owner && api.equal_sid(owner, sid) &&
              api.set_security(handle, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                               nullptr, nullptr, acl, nullptr) == ERROR_SUCCESS;
    if (existing) LocalFree(existing);
    return ok;
  };
  bool ok = protect(file);
  bool replace = created;
  if (ok && !created) {
    char bytes[34]{};
    DWORD read = 0;
    const bool read_ok = ReadFile(file, bytes, sizeof(bytes), &read, nullptr) != 0;
    if (!read_ok) ok = false;
    else {
      if (read == 33 && bytes[32] == '\n') key.assign(bytes, 32);
      replace = !ValidAdminKey(key);
    }
  }
  CloseHandle(file);
  if (ok && replace) {
    try { key = NewAdminKey(); } catch (...) { return false; }
    std::filesystem::path tmp = path; tmp += ".tmp";
    HANDLE temporary = CreateFileW(tmp.c_str(), GENERIC_READ | GENERIC_WRITE | READ_CONTROL | WRITE_DAC,
                                   0, &attrs, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (temporary == INVALID_HANDLE_VALUE &&
        (GetLastError() == ERROR_FILE_EXISTS || GetLastError() == ERROR_ALREADY_EXISTS))
      temporary = CreateFileW(tmp.c_str(), GENERIC_READ | GENERIC_WRITE | READ_CONTROL | WRITE_DAC,
                              0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (temporary == INVALID_HANDLE_VALUE) return false;
    ok = protect(temporary);
    CloseHandle(temporary);
    if (ok) ok = DurableWrite(path, key + "\n", true, false);
  }
#else
  int file = open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
  bool created = file >= 0;
  if (!created && errno == EEXIST) file = open(path.c_str(), O_RDONLY | O_NOFOLLOW);
  if (file < 0) return false;
  struct stat st{};
  bool ok = fstat(file, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() && fchmod(file, 0600) == 0;
  bool replace = created;
  if (ok && !created) {
    char bytes[34]{};
    const ssize_t n = read(file, bytes, sizeof(bytes));
    if (n < 0) ok = false;
    else {
      if (n == 33 && bytes[32] == '\n') key.assign(bytes, 32);
      replace = !ValidAdminKey(key);
    }
  }
  if (close(file) != 0) ok = false;
  if (ok && replace) {
    try { key = NewAdminKey(); } catch (...) { return false; }
    ok = DurableWrite(path, key + "\n", true, false);
  }
#endif
  return ok && ValidAdminKey(key);
}

}  // namespace larecomp::online
