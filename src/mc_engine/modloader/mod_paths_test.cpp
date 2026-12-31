// A check of mod folder lookups, browser scans, switches and update publication. Build:
//   cmake --build <build dir> --target larecomp_mod_paths_test, then run it; exit 0 = passed.
// On a case-insensitive file system (Windows, macOS) the folder scans cannot tell the spellings apart, so the checks that need a Linux file system
// are made only where a probe finds one; PickNoCase and the other pure rules are checked everywhere.

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <limits>
#include <map>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "modloader.h"
#include "modsbrowser/local_mod_scan_rules.h"
#include "modsbrowser/local_mod_switch_rules.h"
#include "modsbrowser/local_remote_scan_rules.h"
#include "modsbrowser/mod_download_publish_rules.h"

namespace fs = std::filesystem;
using namespace mc::modloader;

namespace {

int g_checks = 0;
int g_failed = 0;

#define CHECK(cond)                                                     \
  do {                                                                  \
    ++g_checks;                                                         \
    if (!(cond)) {                                                      \
      ++g_failed;                                                       \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
    }                                                                   \
  } while (0)

void MakeDir(const fs::path& p) {
  std::error_code ec;
  fs::create_directories(p, ec);
}

void MakeFile(const fs::path& p) {
  MakeDir(p.parent_path());
  std::ofstream(p) << "x";
}

bool IsDir(const fs::path& p) {
  std::error_code ec;
  return fs::is_directory(p, ec);
}

std::string Leaf(const fs::path& p) { return p.filename().string(); }

struct HeldModScan {
  std::function<void()> work;
  int starts = 0;

  void operator()(std::function<void()> task) {
    ++starts;
    CHECK(!work);
    if (!work) work = std::move(task);
  }

  void Finish() {
    auto task = std::exchange(work, {});
    CHECK(task);
    if (task) task();
  }
};

void TestModScanCoalescing() {
  LatestModScan<int> installed, available;
  HeldModScan local, remote;
  installed.Request([] { return 0; });
  available.Request([] { return 0; });
  CHECK(!installed.Poll(local) && !available.Poll(remote));
  for (int refresh = 1; refresh <= 20; ++refresh) {
    installed.Request([refresh] { return refresh; });
    available.Request([refresh] { return refresh; });
    CHECK(!installed.Poll(local) && !available.Poll(remote));
  }
  CHECK(local.starts == 1 && remote.starts == 1);

  local.Finish();
  CHECK(!installed.Poll(local));
  local.Finish();
  const auto latest = installed.Poll(local);
  CHECK(latest && latest->result == 20);
  CHECK(!installed.Scanning() && available.Scanning());
  CHECK(local.starts == 2 && remote.starts == 1);

  installed.Request([] { return 21; });
  CHECK(!installed.Poll(local));
  local.Finish();
  installed.Discard();
  available.Discard();
  CHECK(!installed.Poll(local) && !installed.Scanning() && !available.Scanning());
  available.Request([] { return 22; });
  CHECK(!available.Poll(remote) && remote.starts == 1);
  remote.Finish();
  CHECK(!available.Poll(remote));
  remote.Finish();
  const auto reopened = available.Poll(remote);
  CHECK(reopened && reopened->result == 22);
  CHECK(remote.starts == 2 && !available.Scanning());
}

void TestInstalledActionRequestsBothScans() {
  LatestModScan<int> installed, available;
  HeldModScan local, remote;
  std::optional<std::chrono::steady_clock::time_point> waiting_for_servers;
  available.Request([] { return 0; });
  CHECK(!available.Poll(remote));

  RequestModBrowserScans(installed, [] { return 1; }, available, waiting_for_servers);
  CHECK(installed.Scanning() && waiting_for_servers.has_value());
  CHECK(!installed.Poll(local));
  local.Finish();
  const auto local_after = installed.Poll(local);
  CHECK(local_after && local_after->result == 1);

  // A server snapshot becomes available while the old comparison is still running.
  available.Request([] { return 1; });
  remote.Finish();
  CHECK(!available.Poll(remote));
  remote.Finish();
  const auto remote_after = available.Poll(remote);
  CHECK(remote_after && remote_after->result == 1);
}

void TestModScanFailuresAndLifetime() {
  const auto unavailable = std::make_error_code(std::errc::resource_unavailable_try_again);
  LatestModScan<int> scan;
  HeldModScan backend;
  scan.Request([] { return 3; });
  const auto launch_failure = scan.Poll([&](auto) { throw std::system_error(unavailable); });
  CHECK(launch_failure && !launch_failure->result && !scan.Scanning());
  scan.Request([&]() -> int { throw std::system_error(unavailable); });
  CHECK(!scan.Poll(backend));
  backend.Finish();
  const auto execution_failure = scan.Poll(backend);
  CHECK(execution_failure && !execution_failure->result && !scan.Scanning());

  int executed = 0;
  {
    LatestModScan<int> closing;
    closing.Request([&] { return ++executed; });
    CHECK(!closing.Poll(backend));
    closing.Request([&] { return executed += 10; });
  }
  backend.Finish();
  CHECK(executed == 1);
}

void TestModScanChildrenJoinOnFailure() {
  const auto unavailable = std::make_error_code(std::errc::resource_unavailable_try_again);
  std::promise<void> release;
  const auto gate = release.get_future().share();
  std::atomic<int> completed{0};
  int launches = 0;
  bool caught = false;
  try {
    RunModScanChildren(6, [&] {
      if (gate.wait_for(std::chrono::seconds(2)) == std::future_status::ready) ++completed;
    }, [&](auto work) {
      if (++launches == 3) {
        release.set_value();
        throw std::system_error(unavailable);
      }
      return std::jthread(std::move(work));
    });
  } catch (const std::system_error& error) {
    caught = error.code() == unavailable;
  }
  CHECK(caught && launches == 3 && completed == 2);

  caught = false;
  completed = 0;
  try {
    RunModScanChildren(6, [&] { if (++completed == 1) throw std::system_error(unavailable); });
  } catch (const std::system_error& error) {
    caught = error.code() == unavailable;
  }
  CHECK(caught && completed == 6);
}

void TestPureRules() {
  CHECK(LowerAscii('A') == 'a');
  CHECK(LowerAscii('Z') == 'z');
  CHECK(LowerAscii('a') == 'a');
  CHECK(LowerAscii('_') == '_');
  CHECK(LowerAscii('@') == '@');   // the character before 'A'
  CHECK(LowerAscii('[') == '[');   // the character after 'Z'
  CHECK(LowerAscii(char(0xC4)) == char(0xC4));  // not ASCII: left alone, whatever the locale

  CHECK(EqualsNoCase("rims", "RIMS"));
  CHECK(EqualsNoCase("Textures_Replace", "textures_replace"));
  CHECK(EqualsNoCase("", ""));
  CHECK(!EqualsNoCase("rims", "rim"));
  CHECK(!EqualsNoCase("rims", "rimz"));
  CHECK(!EqualsNoCase("rims", "rims "));

  // The exact spelling wins, whatever sorts first.
  CHECK(PickNoCase({"Rims", "rims"}, "rims") == 1);
  CHECK(PickNoCase({"rims", "Rims"}, "rims") == 0);
  CHECK(PickNoCase({"RIMS", "rims", "Rims"}, "Rims") == 2);
  // No exact spelling: the first in byte order, not in the order the file system listed them.
  CHECK(PickNoCase({"RIMS", "Rims"}, "rims") == 0);   // "RIMS" < "Rims"
  CHECK(PickNoCase({"Rims", "RIMS"}, "rims") == 1);
  CHECK(PickNoCase({"zzz", "Rims", "aaa"}, "rims") == 1);
  CHECK(PickNoCase({"zzz", "aaa"}, "rims") == -1);
  CHECK(PickNoCase({}, "rims") == -1);
  CHECK(PickNoCase({"rimsx", "xrims", "rim"}, "rims") == -1);  // a longer or shorter name is another name
}

void TestFolders(const fs::path& root) {
  // A probe of the file system: does it tell "Probe" from "probe"?
  MakeDir(root / "ProbeCase");
  const bool case_sensitive = !IsDir(root / "probecase");

  const fs::path mod = root / "game" / "Mods" / "Sonic";
  MakeDir(mod / "Rims");
  MakeDir(mod / "FILES" / "Textures_Replace");
  MakeFile(mod / "Vehicles");            // a FILE with the vehicles folder's name is not that folder
  MakeFile(mod / "sonic.obj");

  const fs::path rims = FindDirNoCase(mod, "rims");
  CHECK(IsDir(rims));
  const fs::path files = FindDirNoCase(mod, "files");
  CHECK(IsDir(files));
  CHECK(IsDir(FindDirNoCase(files, "textures_replace")));
  CHECK(IsDir(FindDirNoCase(FindDirNoCase(mod, "files"), "textures_replace")));
  CHECK(!IsDir(FindDirNoCase(mod, "vehicles")));          // only a file of that name: no such folder
  CHECK(!IsDir(FindDirNoCase(mod, "music")));             // nothing of the name
  CHECK(Leaf(FindDirNoCase(mod, "music")) == "music");     // the caller's own spelling comes back for a name nothing matches
  CHECK(!IsDir(FindDirNoCase(root / "no" / "such", "rims")));  // a folder that is not there: no throw, no folder
  // FindChildNoCase without the directory rule finds the file too.
  CHECK(fs::exists(FindChildNoCase(mod, "vehicles", /*want_directory=*/false)));
  if (case_sensitive) {
    CHECK(Leaf(rims) == "Rims");
    CHECK(Leaf(files) == "FILES");
    CHECK(Leaf(FindDirNoCase(files, "textures_replace")) == "Textures_Replace");
    // Two spellings of one name: the exact one wins, else the first in byte order.
    MakeDir(mod / "music");
    MakeDir(mod / "Music");
    CHECK(Leaf(FindDirNoCase(mod, "music")) == "music");
    CHECK(Leaf(FindDirNoCase(mod, "MUSIC")) == "Music");   // "Music" < "music"
    // A file that matches too does not hide the folder, even where the file's name sorts first.
    const fs::path other = root / "game2" / "mod";
    MakeFile(other / "VEHICLES");
    MakeDir(other / "Vehicles");
    CHECK(IsDir(FindDirNoCase(other, "vehicles")));
    CHECK(Leaf(FindDirNoCase(other, "vehicles")) == "Vehicles");
  }

  // ModRootDir: the three names in order, in any case.
  const fs::path exe = root / "game";
  CHECK(IsDir(ModRootDir(exe)));
  CHECK(IsDir(ModRootDir(exe) / "Sonic"));      // found the Mods folder the way it is spelled
  const fs::path empty_exe = root / "bare";
  MakeDir(empty_exe);
  CHECK(Leaf(ModRootDir(empty_exe)) == "modloader");     // none present: the name anything that creates it uses
  CHECK(!IsDir(ModRootDir(empty_exe)));
  MakeDir(empty_exe / "MODELS");
  CHECK(IsDir(ModRootDir(empty_exe)));
  MakeDir(empty_exe / "MoDs");
  CHECK(Leaf(ModRootDir(empty_exe)).size() == 4 || !case_sensitive);   // "mods" before "models"
  if (case_sensitive) {
    CHECK(Leaf(ModRootDir(empty_exe)) == "MoDs");
    MakeDir(empty_exe / "Modloader");
    CHECK(Leaf(ModRootDir(empty_exe)) == "Modloader");    // "modloader" before "mods"
  }
}

void TestReserved() {
  CHECK(IsReservedModFolder(""));
  CHECK(IsReservedModFolder(".cache"));
  CHECK(IsReservedModFolder("textures_dump"));
  CHECK(IsReservedModFolder("Textures_Dump"));
  CHECK(IsReservedModFolder("TEXTURES_REPLACE"));
  CHECK(IsReservedModFolder("music"));
  CHECK(IsReservedModFolder("Music"));
  CHECK(!IsReservedModFolder("musical"));
  CHECK(!IsReservedModFolder("my music"));
  CHECK(!IsReservedModFolder("Sonic"));
  CHECK(!IsReservedModFolder("textures"));
}

void TestLocalScanFixture(const fs::path& root) {
  CHECK(VisitLocalModDirectories(root, [](const fs::path&) { CHECK(false); return true; }) ==
        LocalScanState::kComplete);
  CHECK(ReadLocalModTotals(root).missing);

  const auto keep = root / "keep";
  MakeFile(keep / "one.txt");
  MakeFile(keep / "nested" / "two.txt");
  MakeFile(root / "remove" / "one.txt");
  MakeFile(root / "loose.txt");
  int kept = 0;
  const auto add = [&](const fs::path& dir) {
    if (dir.filename() == "remove") {
      std::error_code ec;
      fs::remove_all(dir, ec);
      CHECK(!ec);
      CHECK(ReadLocalModTotals(dir).missing);
      return false;
    }
    CHECK(dir == keep);
    const auto totals = ReadLocalModTotals(dir);
    CHECK(totals.bytes == 2 && totals.files == 2);
    CHECK(!totals.partial && !totals.missing);
    ++kept;
    return true;
  };
  CHECK(VisitLocalModDirectories(root, add) == LocalScanState::kPartial);
  CHECK(VisitLocalModDirectories(root, add) == LocalScanState::kComplete);
  CHECK(kept == 2);

  MakeFile(keep / "gone.txt");
  const auto remove_before_size = [](const fs::directory_entry& entry, std::error_code& ec) {
    if (entry.path().filename() == "gone.txt") {
      CHECK(fs::remove(entry.path(), ec) && !ec);
    }
    return LocalFileSize{}(entry, ec);
  };
  const auto totals = ReadLocalModTotals(keep, remove_before_size);
  CHECK(totals.bytes == 2 && totals.files == 2);
  CHECK(totals.partial && !totals.missing);
}

struct ScanEntry {
  fs::path name;
  fs::file_type type;
  std::uintmax_t bytes = 0;
  std::errc status_error{};
  std::errc size_error{};
  fs::file_type target_type = fs::file_type::not_found;

  const fs::path& path() const { return name; }
  fs::file_status symlink_status(std::error_code& ec) const {
    ec = std::make_error_code(status_error);
    return fs::file_status(type);
  }
  fs::file_status status(std::error_code& ec) const {
    ec = std::make_error_code(status_error);
    return fs::file_status(type == fs::file_type::symlink ? target_type : type);
  }
  std::uintmax_t file_size(std::error_code& ec) const {
    ec = std::make_error_code(size_error);
    return ec ? (std::numeric_limits<std::uintmax_t>::max)() : bytes;
  }
};

struct ScanDirectory {
  std::vector<ScanEntry> entries;
  std::errc open_error{};
  std::size_t fail_advance_at = 0;
};

// Supply permission and iterator errors without depending on the test user's privileges.
class ScanIterator {
 public:
  static inline std::map<fs::path, ScanDirectory> directories;

  ScanIterator() = default;
  ScanIterator(const fs::path& dir, std::error_code& ec) {
    const auto found = directories.find(dir);
    if (found == directories.end()) {
      ec = std::make_error_code(std::errc::no_such_file_or_directory);
      return;
    }
    directory_ = &found->second;
    ec = std::make_error_code(directory_->open_error);
  }

  bool operator!=(const ScanIterator& other) const {
    if (AtEnd() || other.AtEnd()) return AtEnd() != other.AtEnd();
    return directory_ != other.directory_ || index_ != other.index_;
  }
  const ScanEntry& operator*() const { return directory_->entries[index_]; }
  void increment(std::error_code& ec) {
    ++index_;
    if (index_ == directory_->fail_advance_at) ec = std::make_error_code(std::errc::io_error);
  }

 private:
  bool AtEnd() const { return !directory_ || index_ == directory_->entries.size(); }
  const ScanDirectory* directory_ = nullptr;
  std::size_t index_ = 0;
};

void TestLocalScanErrors() {
  using enum fs::file_type;
  using enum std::errc;
  constexpr auto max_bytes = (std::numeric_limits<std::uint64_t>::max)();
  ScanIterator::directories = {
      {"blocked-root", {{{"unreachable", directory}}, permission_denied}},
      {"interrupted-root", {{{"keep", directory}, {"unreachable", directory}}, {}, 1}},
      {"status-root", {{{"denied", directory, 0, permission_denied}, {"gone", not_found}, {"keep", directory}}}},
      {"mixed-root", {{{"denied", directory}, {"replaced", directory}, {"keep", directory}, {"nested", directory}}}},
      {"denied", {{{"unreachable", regular, 99}}, permission_denied}},
      {"replaced", {{}, not_a_directory}},
      {"keep", {{{"readable", regular, 13}}}},
      {"nested", {{{"branch-a", directory}, {"denied", directory}, {"branch-b", directory},
                   {"gone-dir", directory}, {"interrupted", directory}, {"readable", regular, 37},
                   {"gone-file", regular, 0, {}, no_such_file_or_directory},
                   {"denied-file", regular, 0, permission_denied}}}},
      {"branch-a", {{{"inside-a", regular, 41}}}},
      {"branch-b", {{{"inside-b", regular, 43}}}},
      {"interrupted", {{{"first", regular, 47}, {"unreachable", regular, 99}}, {}, 1}},
      {"links", {{{"directory-link", symlink, 0, {}, {}, directory}, {"file-link", symlink, 53, {}, {}, regular},
                   {"broken-link", symlink}, {"pipe", fifo}}}},
      {"overflow", {{{"huge", regular, max_bytes - 2}, {"more", regular, 3}}}},
  };

  std::vector<fs::path> seen;
  const auto add = [&](const fs::path& dir) { seen.push_back(dir); return true; };
  CHECK(VisitLocalModDirectories<ScanIterator>("blocked-root", add) == LocalScanState::kInaccessible);
  CHECK(seen.empty());
  for (const char* root : {"interrupted-root", "status-root"}) {
    seen.clear();
    CHECK(VisitLocalModDirectories<ScanIterator>(root, add) == LocalScanState::kPartial);
    CHECK(seen == std::vector<fs::path>{"keep"});
  }

  const auto file_size = [](const ScanEntry& entry, std::error_code& ec) { return entry.file_size(ec); };
  const auto check_totals = [&](const fs::path& dir, std::uint64_t bytes, std::uint64_t files, bool partial) {
    const auto totals = ReadLocalModTotals<ScanIterator>(dir, file_size);
    CHECK(totals.bytes == bytes && totals.files == files);
    CHECK(totals.partial == partial && !totals.missing);
  };
  check_totals("keep", 13, 1, false);
  check_totals("denied", 0, 0, true);
  check_totals("nested", 168, 4, true);
  check_totals("links", 53, 1, true);
  check_totals("overflow", max_bytes - 2, 1, true);
  CHECK(ReadLocalModTotals<ScanIterator>("replaced", file_size).missing);

  seen.clear();
  const auto collect = [&](const fs::path& dir) {
    const auto totals = ReadLocalModTotals<ScanIterator>(dir, file_size);
    if (totals.missing) return false;
    seen.push_back(dir);
    return !totals.partial;
  };
  CHECK(VisitLocalModDirectories<ScanIterator>("mixed-root", collect) == LocalScanState::kPartial);
  const std::vector<fs::path> expected{"denied", "keep", "nested"};
  CHECK(seen == expected);
  ScanIterator::directories.clear();
}

using ModFiles = std::map<fs::path, std::string>;

void WriteModFiles(const fs::path& dir, const ModFiles& files) {
  fs::create_directories(dir);
  for (const auto& [relative, bytes] : files) {
    const auto path = dir / relative;
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), std::streamsize(bytes.size()));
    out.close();
    CHECK(out.good());
  }
}

std::string ReadBytes(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  CHECK(file.good());
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

ModFiles ReadModFiles(const fs::path& dir) {
  ModFiles files;
  CHECK(IsDir(dir));
  if (!IsDir(dir)) return files;
  for (const auto& entry : fs::recursive_directory_iterator(dir)) {
    if (entry.is_regular_file()) files.emplace(entry.path().lexically_relative(dir), ReadBytes(entry.path()));
  }
  return files;
}

void TestSwitchRefusesOccupiedDestination(const fs::path& root) {
  using enum LocalModMoveState;
  const ModFiles source{{"nested/payload.bin", std::string("mod\0\xff", 5)}};
  const auto enabled = root / u8"m\u00f3d";
  const auto disabled = root / u8".disabled_m\u00f3d";
  WriteModFiles(enabled, source);
  CHECK(SwitchLocalMod(enabled, disabled).state == kMoved);
  CHECK(!fs::exists(enabled));
  CHECK(ReadModFiles(disabled) == source);

  WriteModFiles(enabled, {{"other.txt", "another mod"}});
  const auto before = ReadModFiles(root);
  CHECK(SwitchLocalMod(disabled, enabled).state == kOccupied);
  CHECK(ReadModFiles(root) == before);

  const auto new_target = root / "raced";
  const auto race = [&](const fs::path& from, const fs::path& to) {
    CHECK(fs::create_directory(to));
    return RenameLocalModNoReplace(from, to);
  };
  CHECK(SwitchLocalMod(disabled, new_target, race).state == kOccupied);
  CHECK(fs::is_empty(new_target));
  CHECK(ReadModFiles(root) == before);

  // The source may have changed type since the browser listed it.
  WriteModFiles(root, {{"from.bin", "source"}, {"to.bin", "destination"}});
  const auto before_file_move = ReadModFiles(root);
  CHECK(SwitchLocalMod(root / "from.bin", root / "to.bin").state == kOccupied);
  CHECK(ReadModFiles(root) == before_file_move);
}

void TestSwitchMoveFailure(const fs::path& root) {
  using enum LocalModMoveState;
  const auto from = root / "mod";
  const auto to = root / ".disabled_mod";
  WriteModFiles(from, {{"data.bin", std::string("original\0\xfe", 10)}});
  const auto before = ReadModFiles(root);
#if defined(_WIN32)
  const HANDLE held = CreateFileW(from.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  CHECK(held != INVALID_HANDLE_VALUE);
  if (held == INVALID_HANDLE_VALUE) return;
  const auto move = SwitchLocalMod(from, to);
  CHECK(CloseHandle(held) != 0);
#else
  const auto move = SwitchLocalMod(from, to, [](const fs::path&, const fs::path&) {
    return std::make_error_code(std::errc::permission_denied);
  });
#endif
  CHECK(move.state == kInaccessible);
  CHECK(!fs::exists(to));
  CHECK(ReadModFiles(root) == before);
  CHECK(SwitchLocalMod(from, to).state == kMoved);
  CHECK(!fs::exists(from));
  CHECK(ReadBytes(to / "data.bin") == before.at("mod/data.bin"));
}

void TestModDirectoryMoveFallback(const fs::path& root) {
  const auto from = root / "from";
  const auto to = root / "to";
  const ModFiles original{{"data.bin", "source bytes"}};
  for (const auto lack : {std::errc::function_not_supported, std::errc::invalid_argument,
                          std::errc::operation_not_supported, std::errc::not_supported}) {
    CHECK(ClassifyLocalModMove(std::make_error_code(lack)) == LocalModMoveState::kUnsupported);
    WriteModFiles(from, original);
    const auto unsupported = [&](const auto&, const auto&) { return std::make_error_code(lack); };
    const auto replace = [&](const fs::path& source, const fs::path& target) {
      CHECK(fs::is_directory(target) && fs::is_empty(target));
#if defined(_WIN32)
      // Emulate POSIX rename onto an empty directory on this Windows test host.
      CHECK(RemoveDirectoryW(target.c_str()) != 0);
      return RenameLocalModNoReplace(source, target);
#else
      return ReplaceReservedModDirectory(source, target);
#endif
    };
    CHECK(!MoveModDirectoryWithFallback(from, to, unsupported, replace));
    CHECK(!fs::exists(from) && ReadModFiles(to) == original);
    WriteModFiles(from, {{"other.bin", "competing bytes"}});
    CHECK(MoveModDirectoryWithFallback(from, to, unsupported, replace) == std::errc::file_exists);
    CHECK(ReadModFiles(to) == original && ReadBytes(from / "other.bin") == "competing bytes");
    CHECK(fs::remove(to / "data.bin") && fs::remove(to));
    CHECK(fs::remove(from / "other.bin"));
  }
  const auto unavailable = [](const auto&, const auto&) { return std::make_error_code(std::errc::function_not_supported); };
  WriteModFiles(from, original);
  const auto fail = [](const auto&, const auto& target) {
    CHECK(fs::is_directory(target) && fs::is_empty(target));
    return std::make_error_code(std::errc::io_error);
  };
  CHECK(MoveModDirectoryWithFallback(from, to, unavailable, fail) == std::errc::io_error);
  CHECK(!fs::exists(to) && ReadModFiles(from) == original);
  const auto fill = [](const auto&, const fs::path& target) {
    WriteModFiles(target, {{"other.bin", "arrived during move"}});
    return std::make_error_code(std::errc::directory_not_empty);
  };
  CHECK(MoveModDirectoryWithFallback(from, to, unavailable, fill) == std::errc::directory_not_empty);
  CHECK(ReadBytes(to / "other.bin") == "arrived during move" && IsDir(from));
  CHECK(ClassifyLocalModMove(std::make_error_code(std::errc::io_error)) == LocalModMoveState::kFailed);
}

const ModFiles kPreviousMod{{"mod.toml", "version = \"1\""}, {"nested/old.bin", std::string("old\0\xff", 5)}};
const ModFiles kIncomingMod{{"mod.toml", "version = \"2\""}, {"nested/new.bin", std::string("new\0\xfe", 5)}};

void TestSweepStaleDownloads(const fs::path& root) {
  using larecomp::browser::download::SweepStaleModDownloads;
  const auto stale = root / ".download_Mod_1_2";
  const auto fresh = root / ".download_Mod_3_4";
  const auto other = root / ".download_Mod_1_5_6";
  const auto legacy = root / ".download_Mod";
  const auto unrelated = root / ".download_Mod_7 extra";
  const auto numbered_file = root / ".download_Mod_8_9";
  const auto old = fs::file_time_type::clock::now() - std::chrono::hours(24 * 4);
  for (const auto& folder : {stale, fresh, other, legacy, unrelated}) {
    WriteModFiles(folder, {{"files/payload.bin", "incomplete download"}});
    if (folder != fresh) fs::last_write_time(folder, old);
  }
  MakeFile(numbered_file);
  fs::last_write_time(numbered_file, old);
  SweepStaleModDownloads(root, "Mod");
  CHECK(!fs::exists(stale));
  CHECK(!fs::exists(legacy));
  CHECK(IsDir(other));
  SweepStaleModDownloads(root);
  CHECK(!fs::exists(other));
  CHECK(ReadBytes(fresh / "files/payload.bin") == "incomplete download");
  CHECK(ReadBytes(unrelated / "files/payload.bin") == "incomplete download");
  CHECK(ReadBytes(numbered_file) == "x");
}

void TestUpdatePublicationFailureRestoresPrevious(const fs::path& root) {
  using namespace larecomp::browser::download;
  const auto final = root / "Test.Mod";
  WriteModFiles(final, kPreviousMod);
  WriteModFiles(root / ".old_Test.Mod_1_1", {{"historical.bin", "an older version"}});
  const auto before = ReadModFiles(root);
  fs::path scratch, backup;
  {
    std::error_code ec;
    const ModDownloadAttempt attempt(final, ec);
    CHECK(!ec);
    if (ec) return;
    scratch = attempt.StagedDir().parent_path();
    backup = attempt.BackupDir();
    WriteModFiles(attempt.StagedDir(), kIncomingMod);
    const auto refuse = [&](const fs::path& from, const fs::path& to) {
      if (from == attempt.StagedDir() && to == final) {
        CHECK(!fs::exists(final));
        CHECK(ReadModFiles(backup) == kPreviousMod);
        return std::make_error_code(std::errc::io_error);
      }
      return RenameLocalModNoReplace(from, to);
    };
    const auto error = PublishDownloadedMod(attempt, final, refuse);
    CHECK(error.starts_with("Cannot put Test.Mod in place"));
    CHECK(error.ends_with("Previous installation restored."));
  }
  CHECK(ReadModFiles(root) == before);
  CHECK(!fs::exists(scratch) && !fs::exists(backup));
  CHECK(!fs::exists(ModSibling(final, ".restore_")));
}

void TestBlockedRestoreCanBeRetried(const fs::path& area) {
  using namespace larecomp::browser::download;
  const auto root = area / "mods";
  const auto final = root / "Test.Mod";
  const auto pending = ModSibling(final, ".restore_");
  const ModFiles competing{{"unrelated.bin", "independent mod"}};
  WriteModFiles(final, kPreviousMod);
  WriteModFiles(root / ".old_Test.Mod_1_1", {{"historical.bin", "an older version"}});
  const auto before = ReadModFiles(root);
  fs::path backup;
  {
    std::error_code ec;
    const ModDownloadAttempt attempt(final, ec);
    CHECK(!ec);
    if (ec) return;
    backup = attempt.BackupDir();
    WriteModFiles(attempt.StagedDir(), kIncomingMod);
    const auto race = [&](const fs::path& from, const fs::path& to) {
      if (from == attempt.StagedDir() && to == final) {
        CHECK(!fs::exists(final));
        CHECK(ReadModFiles(backup) == kPreviousMod);
        WriteModFiles(final, competing);
      }
      return RenameLocalModNoReplace(from, to);
    };
    const auto error = PublishDownloadedMod(attempt, final, race);
    CHECK(error.starts_with("Cannot put Test.Mod in place"));
    CHECK(error.find("Could not restore the previous installation") != std::string::npos);
    CHECK(error.find(Utf8(backup)) != std::string::npos);
  }

  CHECK(ReadModFiles(final) == competing);
  CHECK(ReadModFiles(backup) == kPreviousMod);
  CHECK(fs::is_directory(pending / backup.filename()));
  const auto blocked = ReadModFiles(root);
  CHECK(!RestorePendingMod(final).empty());
  CHECK(ReadModFiles(root) == blocked);
  const auto moved_competitor = area / "competing";
  CHECK(!RenameLocalModNoReplace(final, moved_competitor));

  bool restored = false;
  bool saw_original = false;
  CHECK(VisitInstalledModDirectories(root, [&](const fs::path& dir) {
    if (dir == final) saw_original = ReadModFiles(dir) == kPreviousMod;
    return true;
  }, restored) == LocalScanState::kComplete);
  CHECK(restored && saw_original);
  CHECK(ReadModFiles(root) == before);

  // A later failed update still leaves the recovered copy in place.
  {
    std::error_code ec;
    const ModDownloadAttempt retry(final, ec);
    CHECK(!ec);
    if (ec) return;
    CHECK(retry.BackupDir() != backup);
    WriteModFiles(retry.StagedDir(), kIncomingMod);
    const auto refuse_again = [&](const fs::path& from, const fs::path& to) {
      if (from == retry.StagedDir() && to == final) {
        CHECK(ReadModFiles(retry.BackupDir()) == kPreviousMod);
        return std::make_error_code(std::errc::io_error);
      }
      return RenameLocalModNoReplace(from, to);
    };
    CHECK(PublishDownloadedMod(retry, final, refuse_again).ends_with("Previous installation restored."));
  }
  CHECK(ReadModFiles(root) == before);
  CHECK(ReadModFiles(moved_competitor) == competing);
  CHECK(!fs::exists(backup) && !fs::exists(pending));
}

void TestDownloadAttemptIsolation(const fs::path& root) {
  using namespace larecomp::browser::download;
  const auto final = root / "Test.Mod";
  WriteModFiles(final, kPreviousMod);
  std::error_code ec;
  const ModDownloadAttempt first(final, ec);
  CHECK(!ec);
  if (ec) return;
  WriteModFiles(first.StagedDir(), kIncomingMod);
  {
    const ModDownloadAttempt second(final, ec);
    CHECK(!ec);
    if (ec) return;
    CHECK(second.StagedDir() != first.StagedDir());
    CHECK(second.BackupDir() != first.BackupDir());
    CHECK(fs::is_empty(second.StagedDir()));
  }
  SweepStaleModDownloads(root);
  CHECK(ReadModFiles(first.StagedDir()) == kIncomingMod);
  CHECK(PublishDownloadedMod(first, final).empty());
  CHECK(ReadModFiles(final) == kIncomingMod);
  CHECK(ReadModFiles(first.BackupDir()) == kPreviousMod);
}

void TestRestoreRecordSelection(const fs::path& root) {
  using namespace larecomp::browser::download;
  const auto final = root / "Test.Mod";
  const auto pending = ModSibling(final, ".restore_");
  const auto first = root / ".old_Test.Mod_1_1";
  const auto second = root / ".old_Test.Mod_2_2";
  MakeDir(root);
  CHECK(!RecordPendingRestore(final, first));
  CHECK(!RestorePendingMods(root));
  CHECK(!fs::exists(pending));

  MakeFile(pending);
  CHECK(RecordPendingRestore(final, first));
  CHECK(ReadBytes(pending) == "x");
  CHECK(fs::remove(pending));

  WriteModFiles(first, kPreviousMod);
  WriteModFiles(second, kIncomingMod);
  CHECK(!RecordPendingRestore(final, first) && !RecordPendingRestore(final, second));
  MakeDir(pending / ".old_Unrelated_3_3");
  const auto ambiguous = RestorePendingMod(final);
  CHECK(ambiguous.find(Leaf(first)) != std::string::npos && ambiguous.find(Leaf(second)) != std::string::npos);
  CHECK(!fs::exists(final));
  CHECK(RestoreSelectedMod(final, first).empty());
  CHECK(ReadModFiles(final) == kPreviousMod && ReadModFiles(second) == kIncomingMod);
  CHECK(RestorePendingMod(final).empty());
  CHECK(IsDir(pending / ".old_Unrelated_3_3"));
}

void TestDeleteBlockedBackup(const fs::path& root) {
  using namespace larecomp::browser::download;
  const auto final = root / "Test.Mod";
  const auto pending = ModSibling(final, ".restore_");
  const auto blocked = root / ".old_Test.Mod_1_1";
  const auto other = root / ".old_Test.Mod_2_2";
  WriteModFiles(final, kIncomingMod);
  WriteModFiles(blocked, kPreviousMod);
  WriteModFiles(other, kPreviousMod);
  CHECK(!RecordPendingRestore(final, blocked));
  CHECK(!RestoreSelectedMod(final, blocked).empty());
  CHECK(!RecordPendingRestore(final, other));

  CHECK(!DeleteModBackup(blocked));
  CHECK(!fs::exists(blocked) && !fs::exists(pending / blocked.filename()));
  CHECK(ReadModFiles(final) == kIncomingMod);
  CHECK(ReadModFiles(other) == kPreviousMod && IsDir(pending / other.filename()));
  CHECK(!DeleteModBackup(other));
  CHECK(!fs::exists(pending));
}

}  // namespace

int main() {
  TestPureRules();
  TestReserved();
  TestLocalScanErrors();
  TestModScanCoalescing();
  TestInstalledActionRequestsBothScans();
  TestModScanFailuresAndLifetime();
  TestModScanChildrenJoinOnFailure();

  const fs::path root = fs::temp_directory_path() /
                        ("larecomp_mod_paths_test_" +
                         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  if (!fs::create_directory(root, ec)) {
    std::printf("Could not create the mod fixture folder: %s\n", ec.message().c_str());
    return 1;
  }
  TestFolders(root);
  TestLocalScanFixture(root / "local-scan");
  TestSwitchRefusesOccupiedDestination(root / "occupied-switch");
  TestSwitchMoveFailure(root / "failed-switch");
  TestModDirectoryMoveFallback(root / "rename-fallback");
  TestSweepStaleDownloads(root / "stale-downloads");
  TestUpdatePublicationFailureRestoresPrevious(root / "failed-update");
  TestBlockedRestoreCanBeRetried(root / "blocked-restore");
  TestDownloadAttemptIsolation(root / "separate-attempts");
  TestRestoreRecordSelection(root / "restore-selection");
  TestDeleteBlockedBackup(root / "delete-blocked-backup");
  fs::remove_all(root, ec);
  CHECK(!ec);

  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
