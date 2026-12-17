// A check that needs no game, no archive, no renderer and no SDK: how the caches, packs and lists that parallel processes share are written (src/os/file_replace.h), and
// the readers' side of two of them (gpu/cache_file_check.h, native_gfx/d3d12/library_file.h). Build: cmake --build <dir> --target larecomp_file_replace_test
// (CMakeLists.txt); run: larecomp_file_replace_test [<scratch folder>] (exit 0 = passed).
//
// The case of 2026-11-22 (integ-ab-vk-off2): two runs of a test batch built the city hit data at the same time into one cache. Both wrote "<name>.tmp", one
// moved the other's file away, and the second one's rename failed: "the texture file could not be moved into place", the city effects stayed off that session. The
// pipeline caches, the shader packs and their stamps, the Direct3D 12 library and the mod loader's template cache had the same pattern.
//
// What it proves:
//   * THE NAMES: the temporary names are unique per call and per thread (a hundred calls on eight threads give 800 names), in the target's own folder, and
//     IsTempNameOf knows them (and the old "<name>.tmp") and nothing else; SweepStaleTemps removes the old ones of that target only; UniqueTempPath (the write probes'
//     name) makes no file and sweeps nothing;
//   * THE DECISION (hooked tries, no real file system waiting): a first try that works moves once; a busy file is tried again with growing waits until it
//     works; a file that stays busy with the SAME bytes in place is a success (kAlreadyThere, the temporary file removed, the old file untouched); with other bytes it
//     is a failure that leaves the old file alone and removes the temporary one; an error that is not "busy" is not tried again;
//   * THE FILES: a move over nothing, over an old file; on Windows an old file that another handle holds open without delete sharing (what a reader's ifstream
//     does): other bytes fail, the same bytes pass, and a handle that is let go after 120 ms is waited for;
//   * WriteFileReplacing (what the pipeline caches, the stamps, the shader packs and the template cache use): folders made, an empty file, no temporary file left,
//     a failure with a reason that leaves the old file alone;
//   * THE RACE: eight threads write the same bytes to one target through their own temporary files, twenty rounds, and every one ends kMoved or kAlreadyThere with the
//     right bytes in place and no temporary file left; six writers with DIFFERENT whole files (two games with different pipeline records) leave one of the whole
//     files, never a mix;
//   * A READER DURING THE REPLACE: a reader that opens and reads the file over and over while three writers replace it sees only whole files (each one checks itself:
//     magic, length, hash), never a missing file, never half of one;
//   * THE READERS' CHECKS: the record count of a pipeline cache is believed only when the file can hold that many records; the Direct3D 12 library file is SEALED
//     (header, size and hash match), LEGACY (no header) or DAMAGED (cut short, a flipped byte in the library or in the header, a header of another file, a byte too many).

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "gpu/cache_file_check.h"
#include "isoinstaller/iso_extract_publish.h"
#include "isoinstaller/remembered_install_path.h"
#include "native_gfx/d3d12/library_file.h"
#include "os/file_replace.h"

using namespace larecomp::os;
namespace fs = std::filesystem;
namespace lf = mcla::native_gfx::library_file;

namespace {

int g_checks = 0;
int g_failed = 0;

#define CHECK(cond)                                                          \
  do {                                                                       \
    ++g_checks;                                                              \
    if (!(cond)) {                                                           \
      ++g_failed;                                                            \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);            \
    }                                                                        \
  } while (0)

void Write(const fs::path& path, const std::string& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), std::streamsize(bytes.size()));
}

std::string Read(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

enum class ReadResult { kRead, kMissing, kError };

struct ReplaceRead {
  ReadResult result;
  std::string bytes;
};

ReplaceRead ReadDuringReplace(const fs::path& path) {
  std::string bytes;
  char buffer[8192];
#if defined(_WIN32)
  // The new name can be visible before MoveFileExW closes its DELETE handle.
  // ifstream lacks delete sharing and can fail to open a file that is present.
  const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    const DWORD error = GetLastError();
    return {(error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) ? ReadResult::kMissing : ReadResult::kError, {}};
  }
  DWORD count = 0;
  BOOL ok;
  while ((ok = ReadFile(file, buffer, sizeof(buffer), &count, nullptr)) && count != 0) {
    bytes.append(buffer, count);
  }
  const bool closed = CloseHandle(file) != 0;
#else
  std::FILE* file = std::fopen(path.c_str(), "rb");
  if (!file) return {(errno == ENOENT || errno == ENOTDIR) ? ReadResult::kMissing : ReadResult::kError, {}};
  size_t count;
  while ((count = std::fread(buffer, 1, sizeof(buffer), file)) != 0) {
    bytes.append(buffer, count);
  }
  const bool ok = std::ferror(file) == 0;
  const bool closed = std::fclose(file) == 0;
#endif
  if (!ok || !closed) return {ReadResult::kError, {}};
  return {ReadResult::kRead, std::move(bytes)};
}

// Bytes that differ from one `seed` to the next and cross the 1 MiB chunk of SameFileContent.
std::string Bytes(size_t size, uint32_t seed) {
  std::string out(size, '\0');
  uint32_t x = seed * 2654435761u + 1;
  for (char& c : out) {
    x = x * 1664525u + 1013904223u;
    c = char(x >> 24);
  }
  return out;
}

size_t CountTemps(const fs::path& folder) {
  size_t n = 0;
  for (const auto& e : fs::directory_iterator(folder)) {
    if (e.path().extension() == ".tmp") ++n;
  }
  return n;
}

// A file that checks itself: magic, a version number, the length of the body, the body, and a hash of all that. A reader that gets half of one, or a mix of two, fails
// CheckVersioned; that is what the real formats' readers do with their own magic, sizes and hashes.
uint64_t Fnv(const std::string& bytes, size_t n) {
  uint64_t h = 1469598103934665603ull;
  for (size_t i = 0; i < n; ++i) {
    h ^= uint8_t(bytes[i]);
    h *= 1099511628211ull;
  }
  return h;
}

std::string MakeVersioned(uint32_t id, size_t body_size) {
  std::string out("VERS", 4);
  out.append(reinterpret_cast<const char*>(&id), 4);
  const uint64_t n = body_size;
  out.append(reinterpret_cast<const char*>(&n), 8);
  out += Bytes(body_size, id);
  const uint64_t h = Fnv(out, out.size());
  out.append(reinterpret_cast<const char*>(&h), 8);
  return out;
}

// The id of a whole versioned file, 0 for anything else (ids start at 1).
uint32_t CheckVersioned(const std::string& bytes) {
  if (bytes.size() < 24 || bytes.compare(0, 4, "VERS") != 0) return 0;
  uint32_t id = 0;
  uint64_t n = 0;
  uint64_t h = 0;
  std::memcpy(&id, bytes.data() + 4, 4);
  std::memcpy(&n, bytes.data() + 8, 8);
  if (n != bytes.size() - 24) return 0;
  std::memcpy(&h, bytes.data() + bytes.size() - 8, 8);
  return h == Fnv(bytes, bytes.size() - 8) ? id : 0;
}

void TestNames(const fs::path& dir) {
  CHECK(IsTempNameOf("tex.bin.tmp", "tex.bin"));
  CHECK(IsTempNameOf("tex.bin.1234.7.tmp", "tex.bin"));
  CHECK(!IsTempNameOf("tex.bin", "tex.bin"));
  CHECK(!IsTempNameOf("tex.bin.tmpx", "tex.bin"));
  CHECK(!IsTempNameOf("tex.bin.body", "tex.bin"));
  CHECK(!IsTempNameOf("tex.binx.tmp", "tex.bin"));  // another file's temporary name
  CHECK(!IsTempNameOf("other.tmp", "tex.bin"));
  CHECK(!IsTempNameOf(".tmp", ""));
  CHECK(!IsTempNameOf("tex.bin.tm", "tex.bin"));

  const fs::path target = dir / "names" / "tex.bin";
  fs::create_directories(target.parent_path());
  std::set<std::string> seen;
  const fs::path first = TempPathFor(target);
  CHECK(first.parent_path() == target.parent_path());
  CHECK(first != target);
  CHECK(IsTempNameOf(first.filename().string(), "tex.bin"));
  seen.insert(first.string());
  CHECK(TempPathFor(target) != first);

  std::vector<std::vector<std::string>> per_thread(8);
  std::vector<std::thread> pool;
  for (size_t t = 0; t < per_thread.size(); ++t) {
    pool.emplace_back([&, t] {
      for (int i = 0; i < 100; ++i) per_thread[t].push_back(TempPathFor(target).string());
    });
  }
  for (std::thread& t : pool) t.join();
  size_t total = 0;
  for (const auto& names : per_thread) {
    for (const std::string& name : names) {
      seen.insert(name);
      ++total;
    }
  }
  CHECK(total == 800);
  CHECK(seen.size() == 801);  // the first one and the 800: none twice
}

void TestSweep(const fs::path& dir) {
  const fs::path folder = dir / "sweep";
  fs::create_directories(folder);
  const auto old_time = fs::file_time_type::clock::now() - std::chrono::hours(3);
  const char* old_names[] = {"x.bin.tmp", "x.bin.123.4.tmp", "x.bin.9.9.tmp"};
  for (const char* name : old_names) {
    Write(folder / name, "old");
    fs::last_write_time(folder / name, old_time);
  }
  Write(folder / "x.bin.999.1.tmp", "fresh");  // a live writer's
  Write(folder / "x.bin", "the file");
  fs::last_write_time(folder / "x.bin", old_time);
  Write(folder / "x.bin.body", "body");
  fs::last_write_time(folder / "x.bin.body", old_time);
  Write(folder / "y.bin.1.1.tmp", "another target's");
  fs::last_write_time(folder / "y.bin.1.1.tmp", old_time);

  const int removed = SweepStaleTemps(folder / "x.bin", std::chrono::hours(2));
  CHECK(removed == 3);
  for (const char* name : old_names) CHECK(!fs::exists(folder / name));
  CHECK(fs::exists(folder / "x.bin.999.1.tmp"));
  CHECK(fs::exists(folder / "x.bin"));
  CHECK(fs::exists(folder / "x.bin.body"));
  CHECK(fs::exists(folder / "y.bin.1.1.tmp"));
  CHECK(SweepStaleTemps(folder / "x.bin", std::chrono::hours(2)) == 0);
  CHECK(SweepStaleTemps(dir / "no-such-folder" / "x.bin", std::chrono::hours(2)) == 0);  // no folder: nothing, no throw

  const fs::path unicode = dir / "sweep-unicode";
  fs::create_directories(unicode);
  const fs::path unicode_target = unicode / u8"still-\u8ECA.png";
  const fs::path unicode_temp = unicode / u8"still-\u8ECA.png.7.1.tmp";
  const fs::path other_temp = unicode / u8"still-\u99C5.png.7.1.tmp";
  const fs::path ascii_temp = unicode / "ascii.png.7.1.tmp";
  for (const auto& temp : {unicode_temp, other_temp, ascii_temp}) {
    Write(temp, "old");
    fs::last_write_time(temp, old_time);
  }
  CHECK(SweepStaleTemps(unicode_target, std::chrono::hours(2)) == 1);
  CHECK(!fs::exists(unicode_temp));
  CHECK(fs::exists(other_temp));
  CHECK(SweepStaleTemps(unicode / "ascii.png", std::chrono::hours(2)) == 1);
  CHECK(!fs::exists(ascii_temp));
  CHECK(fs::exists(other_temp));
}

void TestSame(const fs::path& dir) {
  const fs::path folder = dir / "same";
  fs::create_directories(folder);
  const std::string a = Bytes((size_t(3) << 20) + 17, 1);
  std::string b = a;
  Write(folder / "a", a);
  Write(folder / "b", b);
  CHECK(SameFileContent(folder / "a", folder / "b"));
  b.back() = char(b.back() ^ 1);  // the last byte, past two whole chunks
  Write(folder / "b", b);
  CHECK(!SameFileContent(folder / "a", folder / "b"));
  b = a;
  b[size_t(1) << 20] = char(b[size_t(1) << 20] ^ 0x40);  // the first byte of the second chunk
  Write(folder / "b", b);
  CHECK(!SameFileContent(folder / "a", folder / "b"));
  Write(folder / "b", a.substr(0, a.size() - 1));  // shorter
  CHECK(!SameFileContent(folder / "a", folder / "b"));
  CHECK(!SameFileContent(folder / "a", folder / "missing"));
  CHECK(!SameFileContent(folder / "missing", folder / "a"));
  Write(folder / "e1", "");
  Write(folder / "e2", "");
  CHECK(SameFileContent(folder / "e1", folder / "e2"));  // two empty files are the same
}

void TestRetryRule() {
  CHECK(ShouldRetryMove(MoveError::kBusy, 1, 6));
  CHECK(ShouldRetryMove(MoveError::kBusy, 5, 6));
  CHECK(!ShouldRetryMove(MoveError::kBusy, 6, 6));  // no attempt left
  CHECK(!ShouldRetryMove(MoveError::kBusy, 1, 1));
  CHECK(!ShouldRetryMove(MoveError::kOther, 1, 6));
  CHECK(!ShouldRetryMove(MoveError::kNone, 1, 6));
}

// A stop (MoveHooks::cancelled) for a move that a scanner holds up: seen before the first try, between the tries, inside a wait (no wait is longer than kCancelSliceMs once a
// stop can come), and in the comparison after a busy move; the temporary file goes and the target is not touched. With no stop hook nothing changes.
void TestCancel(const fs::path& dir) {
  const fs::path folder = dir / "cancel";
  fs::create_directories(folder);
  const std::string mine = Bytes(4096, 21);
  const std::string theirs = Bytes(4096, 22);
  const fs::path target = folder / "t.bin";
  const auto fresh_temp = [&] {
    const fs::path temp = TempPathFor(target);
    Write(temp, mine);
    return temp;
  };
  CHECK(!Succeeded(MoveResult::kCancelled) && !Succeeded(MoveResult::kFailed) && Succeeded(MoveResult::kMoved) && Succeeded(MoveResult::kAlreadyThere));
  MoveOptions options = kLargeFileMoveOptions;  // 21 tries, up to 10.5 s of waiting

  // a stop that is there before the first try: no try, no wait, the temporary file removed, the old file as it was
  {
    Write(target, theirs);
    int tries = 0;
    MoveHooks hooks;
    hooks.try_move = [&](const fs::path&, const fs::path&, std::string*) {
      ++tries;
      return MoveError::kNone;
    };
    hooks.cancelled = [] { return true; };
    int attempts = -1;
    std::string why;
    const fs::path temp = fresh_temp();
    CHECK(MoveIntoPlace(temp, target, &why, options, hooks, &attempts) == MoveResult::kCancelled);
    CHECK(tries == 0 && attempts == 0 && why == "cancelled" && !fs::exists(temp) && CountTemps(folder) == 0 && Read(target) == theirs);
  }

  // a stop that comes after the second refused try: the tries end there, and the waits that were slept stay far below the 10.5 s of the whole budget
  {
    int tries = 0;
    std::vector<int> waits;
    MoveHooks hooks;
    hooks.try_move = [&](const fs::path&, const fs::path&, std::string* why) {
      ++tries;
      *why = "busy";
      return MoveError::kBusy;
    };
    hooks.wait = [&](int ms) { waits.push_back(ms); };
    hooks.cancelled = [&] { return tries >= 2; };
    int attempts = 0;
    std::string why;
    const fs::path temp = fresh_temp();
    CHECK(MoveIntoPlace(temp, target, &why, options, hooks, &attempts) == MoveResult::kCancelled);
    int slept = 0;
    for (int ms : waits) {
      CHECK(ms > 0 && ms <= kCancelSliceMs);
      slept += ms;
    }
    CHECK(tries == 2 && attempts == 2 && slept <= 50 + 100 && !fs::exists(temp) && CountTemps(folder) == 0 && Read(target) == theirs);
  }

  // a stop that comes in the middle of a wait: the wait ends after the slice that saw it (a 1 s wait is not slept to its end)
  {
    int tries = 0;
    int slices = 0;
    MoveOptions long_wait;
    long_wait.max_attempts = 5;
    long_wait.retry_ms = 1000;
    MoveHooks hooks;
    hooks.try_move = [&](const fs::path&, const fs::path&, std::string*) {
      ++tries;
      return MoveError::kBusy;
    };
    hooks.wait = [&](int) { ++slices; };
    hooks.cancelled = [&] { return slices >= 3; };
    const fs::path temp = fresh_temp();
    CHECK(MoveIntoPlace(temp, target, nullptr, long_wait, hooks) == MoveResult::kCancelled);
    CHECK(tries == 1 && slices == 3 && !fs::exists(temp) && Read(target) == theirs);
  }

  // a stop that comes in the comparison after the tries ran out: the temporary file is removed and the answer is the stop, not a failure or "already there"
  {
    const std::string big_a = Bytes(size_t(3) << 20, 31);
    Write(target, big_a);
    const fs::path temp = TempPathFor(target);
    Write(temp, big_a);  // the same bytes: without the stop this is kAlreadyThere
    int looks = 0;
    MoveOptions one_try;
    one_try.max_attempts = 1;
    MoveHooks hooks;
    hooks.try_move = [](const fs::path&, const fs::path&, std::string*) { return MoveError::kBusy; };
    hooks.wait = [](int) {};
    hooks.cancelled = [&] { return ++looks >= 3; };  // 1: before the try, 2: before the first chunk of the comparison, 3: before the second (it stops there), 4: after it
    CHECK(MoveIntoPlace(temp, target, nullptr, one_try, hooks) == MoveResult::kCancelled);
    CHECK(looks == 4 && !fs::exists(temp) && Read(target) == big_a);
    CHECK(!SameFileContent(target, target, [] { return true; }));  // the comparison itself, stopped at its first chunk
    CHECK(SameFileContent(target, target, [] { return false; }) && SameFileContent(target, target));
    CHECK(SameFileContent(folder / "none", folder / "none") == false);
  }

  // a stop that never comes, or no hook at all: the same as before (kMoved, the temporary file gone, the same waits)
  {
    std::vector<int> waits;
    int tries = 0;
    MoveHooks hooks;
    hooks.try_move = [&](const fs::path&, const fs::path&, std::string*) { return ++tries < 3 ? MoveError::kBusy : MoveError::kNone; };
    hooks.wait = [&](int ms) { waits.push_back(ms); };
    const fs::path temp = fresh_temp();
    CHECK(MoveIntoPlace(temp, target, nullptr, MoveOptions{}, hooks) == MoveResult::kMoved && waits == std::vector<int>({40, 80}));
    fs::remove(temp);  // the made-up try moved nothing
    hooks.cancelled = [] { return false; };
    tries = 0;
    waits.clear();
    const fs::path temp2 = fresh_temp();
    CHECK(MoveIntoPlace(temp2, target, nullptr, MoveOptions{}, hooks) == MoveResult::kMoved && waits == std::vector<int>({25, 15, 25, 25, 25, 5}));  // 40 and 80 ms, in slices
    fs::remove(temp2);
    fs::remove(target);
    CHECK(CountTemps(folder) == 0);
  }

  // WriteFileReplacing passes the stop on
  {
    MoveHooks hooks;
    hooks.cancelled = [] { return true; };
    const fs::path file = folder / "w.bin";
    CHECK(WriteFileReplacing(file, "abc", 3, nullptr, {}, hooks) == MoveResult::kCancelled && !fs::exists(file) && CountTemps(folder) == 0);
  }
}

// A stop hook together with the real clock, which is how the city hit build runs MoveIntoPlace (it gives a stop and no wait hook, so every retry sleeps in slices): the
// waits add up to what the options say, a stop that comes from another thread ends the wait within a slice, and a stop removes the temporary file whatever the options
// say about keeping it. Also the comparison after a busy move: it looks at the stop before it reads each chunk.
void TestCancelRealClock(const fs::path& dir) {
  using Clock = std::chrono::steady_clock;
  const fs::path folder = dir / "cancel-real";
  fs::create_directories(folder);
  const std::string mine = Bytes(4096, 41);
  const std::string theirs = Bytes(4096, 42);
  const fs::path target = folder / "t.bin";
  const auto fresh_temp = [&] {
    const fs::path temp = TempPathFor(target);
    Write(temp, mine);
    return temp;
  };
  const auto ms_since = [](Clock::time_point from) { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - from).count(); };
  Write(target, theirs);

  // the waits are slept: three refused tries, then the move works; the waits are 30, 60 and 90 ms. A sleep that did nothing would give 21 tries in a moment (a file held by
  // a scanner would then fail at once instead of being waited for 10.5 s), a wait that was longer than asked would show above the other margin.
  for (const bool with_stop_hook : {true, false}) {
    int tries = 0;
    MoveOptions options;
    options.max_attempts = 5;
    options.retry_ms = 30;
    MoveHooks hooks;  // no wait hook: the real sleeps
    hooks.try_move = [&](const fs::path&, const fs::path&, std::string*) { return ++tries < 4 ? MoveError::kBusy : MoveError::kNone; };
    if (with_stop_hook) hooks.cancelled = [] { return false; };
    const fs::path temp = fresh_temp();
    const auto start = Clock::now();
    const MoveResult result = MoveIntoPlace(temp, target, nullptr, options, hooks);
    const auto elapsed = ms_since(start);
    CHECK(result == MoveResult::kMoved && tries == 4);
    CHECK(elapsed >= 150);   // 180 ms of waiting asked for (a margin for a timer that wakes a little early)
    CHECK(elapsed < 3000);   // not the seconds of a wait that is not cut or is made longer
    fs::remove(temp);  // the made-up try moved nothing
  }

  // a stop that another thread sets in the middle of a long wait ends the wait within a slice: the first wait would be 3 s. The setter waits for the first try, so that a
  // stall of the machine before the try cannot move the stop in front of it; the bound after the stop is generous (a loaded machine) and still far below the 2.9 s that a
  // wait which is not cut would take.
  {
    std::atomic<int> tries{0};
    std::atomic<bool> stop{false};
    std::atomic<Clock::rep> stop_set_at{0};
    MoveOptions options;
    options.max_attempts = 3;
    options.retry_ms = 3000;
    MoveHooks hooks;
    hooks.try_move = [&](const fs::path&, const fs::path&, std::string*) {
      ++tries;
      return MoveError::kBusy;
    };
    hooks.cancelled = [&] { return stop.load(); };
    const fs::path temp = fresh_temp();
    std::thread setter([&] {
      for (int waited = 0; tries.load() == 0 && waited < 5000; ++waited) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      std::this_thread::sleep_for(std::chrono::milliseconds(120));
      stop_set_at = Clock::now().time_since_epoch().count();
      stop = true;
    });
    const auto start = Clock::now();
    const MoveResult result = MoveIntoPlace(temp, target, nullptr, options, hooks);
    const auto returned_at = Clock::now();
    setter.join();
    const auto after_stop = std::chrono::duration_cast<std::chrono::milliseconds>(returned_at - Clock::time_point(Clock::duration(stop_set_at.load()))).count();
    CHECK(result == MoveResult::kCancelled && tries == 1 && !fs::exists(temp) && Read(target) == theirs);
    CHECK(after_stop <= kCancelSliceMs + 1000);  // one slice, and a margin of a second for a loaded machine: the whole wait would be 2.9 s
    CHECK(ms_since(start) < 2500);
  }

  // a stop removes the temporary file when the options say to keep a complete copy of a busy move: before the first try, inside a wait, in the comparison
  {
    MoveOptions keep;
    keep.max_attempts = 4;
    keep.retry_ms = 1000;
    keep.keep_temp_if_busy = true;
    const auto busy = [](const fs::path&, const fs::path&, std::string* why) {
      *why = "busy";
      return MoveError::kBusy;
    };
    {  // control: with no stop the complete copy is kept, and the answer says so
      MoveHooks hooks;
      hooks.try_move = busy;
      hooks.wait = [](int) {};
      hooks.cancelled = [] { return false; };
      std::string why;
      const fs::path temp = fresh_temp();
      CHECK(MoveIntoPlace(temp, target, &why, keep, hooks) == MoveResult::kFailed && fs::exists(temp) && why.find("The complete copy was kept at") != std::string::npos);
      fs::remove(temp);
    }
    {  // before the first try
      MoveHooks hooks;
      hooks.try_move = busy;
      hooks.cancelled = [] { return true; };
      const fs::path temp = fresh_temp();
      CHECK(MoveIntoPlace(temp, target, nullptr, keep, hooks) == MoveResult::kCancelled && !fs::exists(temp) && CountTemps(folder) == 0 && Read(target) == theirs);
    }
    {  // inside the first wait
      int slices = 0;
      MoveHooks hooks;
      hooks.try_move = busy;
      hooks.wait = [&](int) { ++slices; };
      hooks.cancelled = [&] { return slices >= 2; };
      const fs::path temp = fresh_temp();
      CHECK(MoveIntoPlace(temp, target, nullptr, keep, hooks) == MoveResult::kCancelled && slices == 2 && !fs::exists(temp) && CountTemps(folder) == 0 && Read(target) == theirs);
    }
    {  // in the comparison, once the tries ran out: the same bytes are in place, so without the stop this is kAlreadyThere
      const std::string big = Bytes(size_t(3) << 20, 43);
      const fs::path big_target = folder / "big.bin";
      Write(big_target, big);
      const fs::path temp = TempPathFor(big_target);
      Write(temp, big);
      keep.max_attempts = 1;
      int looks = 0;
      MoveHooks hooks;
      hooks.try_move = busy;
      hooks.wait = [](int) {};
      hooks.cancelled = [&] { return ++looks >= 3; };  // 1: before the try, 2: before the first chunk, 3: before the second
      CHECK(MoveIntoPlace(temp, big_target, nullptr, keep, hooks) == MoveResult::kCancelled && !fs::exists(temp) && CountTemps(folder) == 0 && Read(big_target) == big);
    }
  }

  // the comparison looks at the stop BEFORE it reads a chunk: the first look in it changes a byte of the first chunk of the target and says "go on"; a comparison that read
  // the chunk before it looked would have read the old byte, and call the files equal
  {
    const std::string big = Bytes(size_t(3) << 20, 44);
    const fs::path big_target = folder / "look.bin";
    Write(big_target, big);
    const fs::path temp = TempPathFor(big_target);
    Write(temp, big);
    MoveOptions one_try;
    one_try.max_attempts = 1;
    int looks = 0;
    MoveHooks hooks;
    hooks.try_move = [](const fs::path&, const fs::path&, std::string*) { return MoveError::kBusy; };
    hooks.wait = [](int) {};
    hooks.cancelled = [&] {
      if (++looks == 2) {  // the first look of the comparison (1 was before the try)
        std::fstream file(big_target, std::ios::in | std::ios::out | std::ios::binary);
        file.seekp(100);
        file.put(char(big[100] ^ 0x5A));
      }
      return false;
    };
    const MoveResult result = MoveIntoPlace(temp, big_target, nullptr, one_try, hooks);
    const std::string now = Read(big_target);
    CHECK(now.size() == big.size() && now[100] != big[100]);  // the change was made while the look was done
    CHECK(result == MoveResult::kFailed && !fs::exists(temp));  // the comparison read the changed byte: not the same, so not "already there"
  }
  CHECK(CountTemps(folder) == 0);
}

// The decision, with the tries made up and the waits recorded instead of slept.
void TestDecision(const fs::path& dir) {
  const fs::path folder = dir / "decision";
  fs::create_directories(folder);
  const std::string mine = Bytes(4096, 7);
  const std::string theirs = Bytes(4096, 8);
  const fs::path target = folder / "t.bin";
  const auto fresh_temp = [&] {
    const fs::path temp = TempPathFor(target);
    Write(temp, mine);
    return temp;
  };
  std::vector<int> waits;
  MoveHooks hooks;
  hooks.wait = [&](int ms) { waits.push_back(ms); };
  MoveOptions options;  // 6 attempts, 40 ms

  // works at once
  {
    hooks.try_move = [](const fs::path&, const fs::path&, std::string*) { return MoveError::kNone; };
    waits.clear();
    int attempts = 0;
    std::string why;
    const fs::path temp = fresh_temp();
    CHECK(MoveIntoPlace(temp, target, &why, options, hooks, &attempts) == MoveResult::kMoved);
    CHECK(attempts == 1 && waits.empty());
    fs::remove(temp);
  }
  // busy twice, then it works: three tries, the waits grow
  {
    int calls = 0;
    hooks.try_move = [&](const fs::path&, const fs::path&, std::string* why) {
      if (why) *why = "busy";
      return ++calls <= 2 ? MoveError::kBusy : MoveError::kNone;
    };
    waits.clear();
    int attempts = 0;
    const fs::path temp = fresh_temp();
    CHECK(MoveIntoPlace(temp, target, nullptr, options, hooks, &attempts) == MoveResult::kMoved);
    CHECK(attempts == 3);
    CHECK((waits == std::vector<int>{40, 80}));
    fs::remove(temp);
  }
  // busy for ever, the same bytes in place: done, the temporary file removed, the file in place untouched
  {
    Write(target, mine);
    const auto stamp = fs::last_write_time(target);
    hooks.try_move = [](const fs::path&, const fs::path&, std::string* why) {
      if (why) *why = "access denied";
      return MoveError::kBusy;
    };
    waits.clear();
    int attempts = 0;
    std::string why = "unchanged";
    const fs::path temp = fresh_temp();
    CHECK(MoveIntoPlace(temp, target, &why, options, hooks, &attempts) == MoveResult::kAlreadyThere);
    CHECK(attempts == options.max_attempts);
    CHECK(waits.size() == size_t(options.max_attempts - 1));
    CHECK(!fs::exists(temp));
    CHECK(Read(target) == mine && fs::last_write_time(target) == stamp);
    CHECK(why == "unchanged");  // no reason is given for a success
  }
  // busy for ever, other bytes in place: a failure with a reason; the file in place untouched, the temporary file removed
  {
    Write(target, theirs);
    waits.clear();
    int attempts = 0;
    std::string why;
    const fs::path temp = fresh_temp();
    CHECK(MoveIntoPlace(temp, target, &why, options, hooks, &attempts) == MoveResult::kFailed);
    CHECK(attempts == options.max_attempts);
    CHECK(!fs::exists(temp));
    CHECK(Read(target) == theirs);
    CHECK(why == "access denied");
  }
  // busy for ever and nothing in place: a failure
  {
    fs::remove(target);
    const fs::path temp = fresh_temp();
    CHECK(MoveIntoPlace(temp, target, nullptr, options, hooks) == MoveResult::kFailed);
    CHECK(!fs::exists(temp) && !fs::exists(target));
  }
  // an error that is not "busy" is not tried again
  {
    hooks.try_move = [](const fs::path&, const fs::path&, std::string* why) {
      if (why) *why = "the disk is gone";
      return MoveError::kOther;
    };
    waits.clear();
    int attempts = 0;
    std::string why;
    Write(target, theirs);
    fs::path temp = fresh_temp();
    CHECK(MoveIntoPlace(temp, target, &why, options, hooks, &attempts) == MoveResult::kFailed);
    CHECK(attempts == 1 && waits.empty());
    CHECK(why.find("the disk is gone") != std::string::npos);
    CHECK(!fs::exists(temp) && Read(target) == theirs);
    Write(target, mine);  // the same bytes already in place: still done (the job is, whatever the error was)
    temp = fresh_temp();
    CHECK(MoveIntoPlace(temp, target, nullptr, options, hooks, &attempts) == MoveResult::kAlreadyThere);
    CHECK(attempts == 1 && !fs::exists(temp));
  }
  // one attempt only (max_attempts 1) and the waits of a zero retry_ms
  {
    hooks.try_move = [](const fs::path&, const fs::path&, std::string*) { return MoveError::kBusy; };
    waits.clear();
    int attempts = 0;
    MoveOptions once;
    once.max_attempts = 1;
    Write(target, theirs);
    const fs::path temp = fresh_temp();
    CHECK(MoveIntoPlace(temp, target, nullptr, once, hooks, &attempts) == MoveResult::kFailed);
    CHECK(attempts == 1 && waits.empty());
    MoveOptions none;
    none.max_attempts = 0;  // clamped to one
    const fs::path temp2 = fresh_temp();
    CHECK(MoveIntoPlace(temp2, target, nullptr, none, hooks, &attempts) == MoveResult::kFailed);
    CHECK(attempts == 1);
  }
  CHECK(CountTemps(folder) == 0);
}

#if defined(_WIN32)
// A handle that holds the file the way a reader's ifstream does: read and write sharing, no delete sharing.
HANDLE HoldOpen(const fs::path& path) {
  return CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
}
#endif

void TestFiles(const fs::path& dir) {
  const fs::path folder = dir / "files";
  fs::create_directories(folder);
  const std::string mine = Bytes(300000, 21);
  const std::string theirs = Bytes(300000, 22);
  const fs::path target = folder / "tex.bin";

  // over nothing
  fs::path temp = TempPathFor(target);
  Write(temp, mine);
  std::string why;
  CHECK(MoveIntoPlace(temp, target, &why) == MoveResult::kMoved);
  CHECK(!fs::exists(temp) && Read(target) == mine);
  // over an old file
  temp = TempPathFor(target);
  Write(temp, theirs);
  CHECK(MoveIntoPlace(temp, target, &why) == MoveResult::kMoved);
  CHECK(!fs::exists(temp) && Read(target) == theirs);

#if defined(_WIN32)
  MoveOptions quick;
  quick.max_attempts = 3;
  quick.retry_ms = 1;
  // held open, other bytes: the move cannot happen, the old file stays
  {
    HANDLE held = HoldOpen(target);
    CHECK(held != INVALID_HANDLE_VALUE);
    temp = TempPathFor(target);
    Write(temp, mine);
    int attempts = 0;
    CHECK(MoveIntoPlace(temp, target, &why, quick, {}, &attempts) == MoveResult::kFailed);
    CHECK(attempts == 3);
    CHECK(!why.empty());
    CHECK(!fs::exists(temp));
    CloseHandle(held);
    CHECK(Read(target) == theirs);
  }
  // held open, the same bytes: another process wrote it first
  {
    HANDLE held = HoldOpen(target);
    CHECK(held != INVALID_HANDLE_VALUE);
    temp = TempPathFor(target);
    Write(temp, theirs);
    CHECK(MoveIntoPlace(temp, target, &why, quick) == MoveResult::kAlreadyThere);
    CHECK(!fs::exists(temp));
    CloseHandle(held);
    CHECK(Read(target) == theirs);
  }
  // held open and let go after 120 ms: waited for, then moved
  {
    HANDLE held = HoldOpen(target);
    CHECK(held != INVALID_HANDLE_VALUE);
    std::thread release([held] {
      std::this_thread::sleep_for(std::chrono::milliseconds(120));
      CloseHandle(held);
    });
    temp = TempPathFor(target);
    Write(temp, mine);
    int attempts = 0;
    MoveOptions patient;  // 6 tries, 40 ms growing: up to 600 ms
    CHECK(MoveIntoPlace(temp, target, &why, patient, {}, &attempts) == MoveResult::kMoved);
    CHECK(attempts >= 2);
    release.join();
    CHECK(!fs::exists(temp) && Read(target) == mine);
  }
#endif
  CHECK(CountTemps(folder) == 0);
}

void TestRace(const fs::path& dir) {
  const fs::path folder = dir / "race";
  fs::create_directories(folder);
  const fs::path target = folder / "mcla_city_hit_tex.bin";
  const std::string bytes = Bytes((size_t(2) << 20) + 5, 99);
  std::atomic<int> moved{0};
  std::atomic<int> already{0};
  std::atomic<int> failed{0};
  std::vector<std::thread> pool;
  for (int t = 0; t < 8; ++t) {
    pool.emplace_back([&] {
      for (int round = 0; round < 20; ++round) {
        const fs::path temp = TempPathFor(target);
        Write(temp, bytes);
        std::string why;
        switch (MoveIntoPlace(temp, target, &why)) {
          case MoveResult::kMoved: ++moved; break;
          case MoveResult::kAlreadyThere: ++already; break;
          case MoveResult::kFailed:
            ++failed;
            std::printf("  race: a move failed: %s\n", why.c_str());
            break;
          case MoveResult::kCancelled:  // no stop hook here
            ++failed;
            break;
        }
      }
    });
  }
  for (std::thread& t : pool) t.join();
  CHECK(failed == 0);
  CHECK(moved + already == 160);
  CHECK(moved >= 1);
  CHECK(Read(target) == bytes);
  CHECK(CountTemps(folder) == 0);
}

void TestUniqueTempPath(const fs::path& dir) {
  const fs::path folder = dir / "unique";
  fs::create_directories(folder);
  const fs::path target = folder / ".larecomp_write_test";
  const auto old_time = fs::file_time_type::clock::now() - std::chrono::hours(3);
  Write(folder / ".larecomp_write_test.1.1.tmp", "old");
  fs::last_write_time(folder / ".larecomp_write_test.1.1.tmp", old_time);
  const fs::path a = UniqueTempPath(target);
  const fs::path b = UniqueTempPath(target);
  CHECK(a != b);
  CHECK(a.parent_path() == folder);
  CHECK(IsTempNameOf(a.filename().string(), ".larecomp_write_test"));
  CHECK(!fs::exists(a) && !fs::exists(b));                         // no file is made
  CHECK(fs::exists(folder / ".larecomp_write_test.1.1.tmp"));      // and nothing is swept
  (void)TempPathFor(target);
  CHECK(!fs::exists(folder / ".larecomp_write_test.1.1.tmp"));     // TempPathFor sweeps the old one
}

void TestWriteFileReplacing(const fs::path& dir) {
  const fs::path folder = dir / "write";
  fs::create_directories(folder);
  const fs::path target = folder / "sub" / "deeper" / "list.bin";  // the folders are made
  const std::string a = Bytes(100000, 31);
  const std::string b = Bytes(70000, 32);
  std::string why;
  CHECK(WriteFileReplacing(target, a.data(), a.size(), &why) == MoveResult::kMoved);
  CHECK(Read(target) == a);
  CHECK(WriteFileReplacing(target, b.data(), b.size(), &why) == MoveResult::kMoved);  // over an old file
  CHECK(Read(target) == b);
  CHECK(Succeeded(WriteFileReplacing(target, b.data(), b.size(), &why)) && Read(target) == b);  // the same bytes again
  CHECK(WriteFileReplacing(target, nullptr, 0, &why) == MoveResult::kMoved);                  // an empty file
  CHECK(fs::exists(target) && fs::file_size(target) == 0);
  CHECK(CountTemps(target.parent_path()) == 0);

  // a folder that cannot be made (a file is in the way): a failure with a reason, the file in the way untouched, no temporary file
  Write(folder / "blocker", "x");
  why.clear();
  CHECK(WriteFileReplacing(folder / "blocker" / "list.bin", a.data(), a.size(), &why) == MoveResult::kFailed);
  CHECK(!why.empty());
  CHECK(Read(folder / "blocker") == "x");
  CHECK(CountTemps(folder) == 0);

  // Force the comparison fallback. The old bytes must be readable on every try, during each wait and after both fallback outcomes.
  const MoveOptions options{.max_attempts = 3};
  int attempts = 0;
  int waits = 0;
  MoveHooks busy;
  busy.try_move = [&](const fs::path&, const fs::path& destination, std::string* reason) {
    ++attempts;
    CHECK(Read(destination) == a);
    if (reason) *reason = "access denied";
    return MoveError::kBusy;
  };
  busy.wait = [&](int) {
    ++waits;
    CHECK(Read(target) == a);
  };
  Write(target, a);
  why.clear();
  CHECK(WriteFileReplacing(target, b.data(), b.size(), &why, options, busy) == MoveResult::kFailed);
  CHECK(why.find("access denied") != std::string::npos);
  CHECK(Read(target) == a);
  CHECK(CountTemps(target.parent_path()) == 0);
  CHECK(WriteFileReplacing(target, a.data(), a.size(), &why, options, busy) == MoveResult::kAlreadyThere);
  CHECK(Read(target) == a);
  CHECK(CountTemps(target.parent_path()) == 0);
  CHECK(attempts == 2 * options.max_attempts);
  CHECK(waits == 2 * (options.max_attempts - 1));
}

void TestMarkerWriteFailures(const fs::path& dir) {
  using namespace larecomp::iso_install;
  const fs::path folder = dir / "marker-write-errors";
  const fs::path marker = folder / kInstallPathFile;
  const fs::path original = dir / "Original Game";
  const fs::path replacement = dir / "New Game";
  const struct {
    TempFileStep step;
    bool same_bytes;
    const char* label;
  } cases[] = {
      {TempFileStep::kWrite, false, "write"},
      {TempFileStep::kFlush, false, "flush"},
      {TempFileStep::kClose, false, "close"},
      {TempFileStep::kClose, true, "close with identical bytes"},
  };
  std::string why;
  for (const auto& test : cases) {
    CHECK(WriteRememberedInstallPath(folder, original, why));
    const std::string before = Read(marker);
    CHECK(!before.empty());
    const fs::path& next = test.same_bytes ? original : replacement;
    int injected = 0;
    int moves = 0;
    const MoveHooks hooks{
        .try_move = [&](const fs::path&, const fs::path&, std::string*) {
          ++moves;
          return MoveError::kOther;
        },
        .wait = {},
        .after_temp_file_step = [&](TempFileStep step, std::ofstream& file, const fs::path& temp) {
          if (step != test.step) return;
          CHECK(temp != marker && temp.parent_path() == folder);
          CHECK(file.good());
          CHECK(file.is_open() == (step != TempFileStep::kClose));
          if (step == TempFileStep::kClose) {
            const auto bytes = next.u8string();
            CHECK(Read(temp) == std::string(bytes.begin(), bytes.end()));
          }
          ++injected;
          file.setstate(std::ios::failbit);
        },
    };
    why.clear();
    CHECK(!WriteRememberedInstallPath(folder, next, why, hooks));
    CHECK(injected == 1);
    CHECK(moves == 0);
    CHECK(why.find("cannot write or close ") == 0);
    CHECK(Read(marker) == before);
    CHECK(CountTemps(folder) == 0);
    CHECK(WriteRememberedInstallPath(folder, next, why));
    CHECK(ReadRememberedInstallPath(folder) == next);
    CHECK(CountTemps(folder) == 0);
    std::printf("  marker %s failure: %d injected, %d moves\n", test.label, injected, moves);
  }
}

void TestRememberedInstallPath(const fs::path& dir) {
  using namespace larecomp::iso_install;
  const fs::path folder = dir / "remembered-install";
  const fs::path marker = folder / kInstallPathFile;
  const fs::path original = dir / "Original Install";
  const fs::path first = dir / u8"Instala\u00E7\u00E3o";
  const fs::path second = dir / u8"\u8ECA Install";
  std::string why;

  const auto bytes_of = [](const fs::path& path) {
    const std::u8string utf8 = path.u8string();
    return std::string(utf8.begin(), utf8.end());
  };
  const fs::path previous_cwd = fs::current_path();
  fs::current_path(dir);
  CHECK(!WriteRememberedInstallPath({}, original, why));
  CHECK(!fs::exists(kInstallPathFile));
  fs::current_path(previous_cwd);
  why.clear();
  CHECK(ReadRememberedInstallPath(folder).empty());
  CHECK(WriteRememberedInstallPath(folder, original, why));
  CHECK(Read(marker) == bytes_of(original));
  CHECK(ReadRememberedInstallPath(folder) == original);
  CHECK(!WriteRememberedInstallPath(folder, {}, why));
  CHECK(why == "game install directory is empty");
  CHECK(Read(marker) == bytes_of(original));
  CHECK(CountTemps(folder) == 0);
  CHECK(WriteRememberedInstallPath(folder, original, why));
  CHECK(Read(marker) == bytes_of(original));
  Write(marker, bytes_of(original) + "\nignored second line\n");
  CHECK(ReadRememberedInstallPath(folder) == original);

  const auto refuse_then_retry = [&](const char* label, const fs::path& previous,
                                     const fs::path& next, const auto& refused_write) {
    const std::string before = Read(marker);
    CHECK(!before.empty());
    CHECK(ReadRememberedInstallPath(folder) == previous);
    why.clear();
    CHECK(!refused_write());
    CHECK(!why.empty());
    const std::string after = Read(marker);
    CHECK(after == before);
    CHECK(ReadRememberedInstallPath(folder) == previous);
    CHECK(CountTemps(folder) == 0);
    std::printf("  remembered install %s: marker digest %016llx -> %016llx (%s)\n", label,
                static_cast<unsigned long long>(Fnv(before, before.size())),
                static_cast<unsigned long long>(Fnv(after, after.size())), why.c_str());
    CHECK(WriteRememberedInstallPath(folder, next, why));
    CHECK(Read(marker) == bytes_of(next));
    CHECK(ReadRememberedInstallPath(folder).u8string() == next.u8string());
    CHECK(CountTemps(folder) == 0);
  };

  const auto injected_refusal = [&](const fs::path& next, MoveError error) {
    int attempts = 0;
    const MoveHooks hooks{
        .try_move = [&](const fs::path& temp, const fs::path& target, std::string* reason) {
          ++attempts;
          CHECK(target == marker);
          CHECK(temp != marker && temp.parent_path() == folder);
          CHECK(Read(temp) == bytes_of(next));
          if (reason) *reason = "fixture refused marker replacement";
          return error;
        },
        .wait = [](int) {},
    };
    const bool written = WriteRememberedInstallPath(folder, next, why, hooks);
    CHECK(attempts == (error == MoveError::kBusy ? MoveOptions{}.max_attempts : 1));
    CHECK(why.find("fixture refused marker replacement") != std::string::npos);
    return written;
  };
  refuse_then_retry("injected refusal", original, first,
                    [&] { return injected_refusal(first, MoveError::kOther); });

#if defined(_WIN32)
  refuse_then_retry("Windows sharing refusal", first, second, [&] {
    // Permit an in-place write and deny replacement so a truncating writer fails this test.
    const HANDLE reader = CreateFileW(marker.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(reader != INVALID_HANDLE_VALUE);
    if (reader == INVALID_HANDLE_VALUE) return true;
    const bool written = WriteRememberedInstallPath(folder, second, why);
    CHECK(CloseHandle(reader) != 0);
    CHECK(why.find("(error 32)") != std::string::npos || why.find("(error 5)") != std::string::npos ||
          why.find("(error 33)") != std::string::npos);
    return written;
  });
#else
  // POSIX permits renaming over an open file. Inject a busy rename for this second retry.
  refuse_then_retry("injected busy refusal", first, second,
                    [&] { return injected_refusal(second, MoveError::kBusy); });
#endif
}

void TestIsoExtractPublication(const fs::path& dir) {
  using larecomp::iso_install::ExtractAndPublishFile;
  enum class Fault { kRead, kWrite, kClose, kMove };
  const struct {
    Fault fault;
    const char* name;
    const char* error_prefix;
  } cases[] = {
      {Fault::kRead, "read", "Failed to read"},
      {Fault::kWrite, "write", "Failed to write"},
      {Fault::kClose, "close", "Failed to close"},
      {Fault::kMove, "move", "fixture refused replacement"},
  };
  const std::string old_bytes = "previous complete archive";
  const std::string replacement = "new archive";
  std::array<uint8_t, 6> buffer{};

  for (const bool replace : {false, true}) {
    for (const auto& test : cases) {
      const auto folder = dir / u8"iso-extract-\u8ECA" / (replace ? "replace" : "fresh") / test.name;
      fs::create_directories(folder);
      const auto target = folder / "archive.bin";
      const auto neighbor = folder / "neighbor.bin";
      Write(neighbor, old_bytes);
      if (replace) Write(target, old_bytes);
      const auto destination_unchanged = [&] {
        return replace ? Read(target) == old_bytes : !fs::exists(target);
      };
      std::atomic<uint64_t> copied{0};
      const auto read_bytes = [&](uint64_t offset, std::span<uint8_t> chunk) {
        CHECK(destination_unchanged());
        CHECK(copied == offset);
        if (offset >= replacement.size() || chunk.size() > replacement.size() - offset) return false;
        std::memcpy(chunk.data(), replacement.data() + offset, chunk.size());
        return true;
      };
      const auto read_with_fault = [&](uint64_t offset, std::span<uint8_t> chunk) {
        return read_bytes(offset, chunk) && !(test.fault == Fault::kRead && offset != 0);
      };
      int moves = 0;
      const MoveHooks hooks{
          .try_move = [&](const fs::path& temp, const fs::path& dest, std::string* why) {
            ++moves;
            CHECK(dest == target);
            CHECK(temp != target && temp.parent_path() == folder);
            CHECK(destination_unchanged());
            CHECK(Read(temp) == replacement);
            *why = "fixture refused replacement";
            return MoveError::kOther;
          },
          .after_temp_file_step = [&](TempFileStep step, std::ofstream& out, const fs::path& temp) {
            if (step == TempFileStep::kWrite && test.fault == Fault::kWrite && copied != 0) {
              out.setstate(std::ios::badbit);
            }
            if (step == TempFileStep::kClose) {
              CHECK(!out.is_open());
              CHECK(Read(temp) == replacement);
              if (test.fault == Fault::kClose) out.setstate(std::ios::failbit);
            }
          },
      };
      std::string error;
      CHECK(!ExtractAndPublishFile(target, replacement.size(), buffer, read_with_fault, copied, error, hooks));
      CHECK(error.starts_with(test.error_prefix));
      CHECK(destination_unchanged());
      CHECK(Read(neighbor) == old_bytes);
      CHECK(CountTemps(folder) == 0);
      CHECK(moves == (test.fault == Fault::kMove ? 1 : 0));
      CHECK(copied == (test.fault == Fault::kRead || test.fault == Fault::kWrite ? buffer.size() : replacement.size()));

      copied = 0;
      CHECK(ExtractAndPublishFile(target, replacement.size(), buffer, read_bytes, copied, error));
      CHECK(Read(target) == replacement);
      CHECK(copied == replacement.size());
      CHECK(CountTemps(folder) == 0);
    }
  }

  const auto folder = dir / "iso-empty";
  fs::create_directories(folder);
  const auto target = folder / ".empty";
  Write(target, old_bytes);
  std::atomic<uint64_t> copied{0};
  std::string error;
  const auto read_empty = [](uint64_t, std::span<uint8_t>) {
    CHECK(false);
    return false;
  };
  CHECK(ExtractAndPublishFile(target, 0, buffer, read_empty, copied, error));
  CHECK(fs::is_regular_file(target) && fs::file_size(target) == 0);
  CHECK(copied == 0);
  CHECK(CountTemps(folder) == 0);
}

void TestIsoExtractSweepsInterruptedCopy(const fs::path& dir) {
  using namespace larecomp::iso_install;
  const auto root = dir / "iso-sweep";
  const auto archives = root / "archives";
  const auto untouched = archives / "other";
  fs::create_directories(untouched);
  const auto stale_name = ".larecomp-iso.123.1.tmp";
  const auto stale_dotfile_name = "_larecomp-iso.123.2.tmp";
  const auto fresh_name = ".larecomp-iso.123.3.tmp";
  const auto unrelated_name = ".larecomp-iso.notes.tmp";
  const auto old = fs::file_time_type::clock::now() - std::chrono::hours(3);
  for (const auto& folder : {root, archives, untouched}) {
    for (const auto* name : {stale_name, stale_dotfile_name, fresh_name, unrelated_name}) {
      Write(folder / name, "partial file");
      if (name != fresh_name) fs::last_write_time(folder / name, old);
    }
  }

  const std::array<IsoEntry, 2> entries{{{"root.bin", 0, 1}, {"archives/archive.bin", 1, 1}}};
  const auto read = [&](uint64_t offset, std::span<uint8_t> chunk) {
    CHECK(!fs::exists(root / stale_name));
    CHECK(!fs::exists(archives / stale_name));
    if (offset >= entries.size() || chunk.size() != 1) return false;
    chunk.front() = static_cast<uint8_t>('a' + offset);
    return true;
  };
  std::atomic<uint64_t> copied{0};
  std::string error;
  CHECK(ExtractIsoEntries(root, entries, read, copied, {}, error));
  CHECK(Read(root / "root.bin") == "a");
  CHECK(Read(archives / "archive.bin") == "b");
  CHECK(copied == 2);
  for (const auto& folder : {root, archives}) {
    CHECK(!fs::exists(folder / stale_name));
    CHECK(!fs::exists(folder / stale_dotfile_name));
    CHECK(Read(folder / fresh_name) == "partial file");
    CHECK(Read(folder / unrelated_name) == "partial file");
    CHECK(CountTemps(folder) == 2);
  }
  for (const auto* name : {stale_name, stale_dotfile_name, fresh_name, unrelated_name}) {
    CHECK(Read(untouched / name) == "partial file");
  }
}

void TestIsoRefusesUnsafePathsBeforeSweeping(const fs::path& dir) {
  using namespace larecomp::iso_install;
  const auto root = dir / "iso-unsafe";
  fs::create_directories(root);
  const auto stale = root / ".larecomp-iso.123.1.tmp";
  Write(stale, "partial file");
  fs::last_write_time(stale, fs::file_time_type::clock::now() - std::chrono::hours(3));
  const auto no_read = [](uint64_t, std::span<uint8_t>) { CHECK(false); return false; };
  for (const auto* unsafe : {"archives\\archive.bin", "drive:archive.bin"}) {
    const std::array<IsoEntry, 2> entries{{{"safe.bin", 0, 1}, {unsafe, 1, 1}}};
    std::atomic<uint64_t> copied{0};
    std::string error;
    CHECK(!ExtractIsoEntries(root, entries, no_read, copied, {}, error));
    CHECK(error == "The ISO contains an unsafe file path.");
    CHECK(Read(stale) == "partial file");
    CHECK(!fs::exists(root / "safe.bin"));
  }
}

void TestIsoBusyMoveKeepsCompleteCopy(const fs::path& dir) {
  using namespace larecomp::iso_install;
  const auto root = dir / "iso-still-busy";
  const auto target = root / "archive.bin";
  fs::path complete;
  const std::array<IsoEntry, 1> entries{{{"archive.bin", 0, 1}}};
  const MoveHooks held{
      .try_move = [&](const fs::path& temp, const fs::path&, std::string* why) {
        complete = temp;
        *why = "sharing violation";
        return MoveError::kBusy;
      },
      .wait = [](int) {},
  };
  std::atomic<uint64_t> copied{0};
  std::string error;
  CHECK(!ExtractIsoEntries(root, entries, [](uint64_t, std::span<uint8_t> chunk) {
    chunk.front() = 'x';
    return true;
  }, copied, {}, error, held));
  CHECK(error.find("sharing violation") != std::string::npos);
  CHECK(error.find("complete copy was kept") != std::string::npos);
  CHECK(!fs::exists(target));
  CHECK(Read(complete) == "x");
  CHECK(copied == 1);
  CHECK(MoveIntoPlace(complete, target, &error) == MoveResult::kMoved);
  CHECK(Read(target) == "x");
  CHECK(CountTemps(root) == 0);
}

#if defined(_WIN32)
void TestReadOnlyCacheUsesShortBudget(const fs::path& dir) {
  const auto folder = dir / "readonly-cache";
  fs::create_directories(folder);
  const auto cache = folder / "cache.bin";
  Write(cache, "old cache");
  const bool read_only = SetFileAttributesW(cache.c_str(), FILE_ATTRIBUTE_READONLY) != 0;
  CHECK(read_only);
  if (!read_only) return;
  int waited_ms = 0;
  const MoveHooks hooks{.wait = [&](int ms) {
    waited_ms += ms;
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
  }};
  std::string why;
  const auto start = std::chrono::steady_clock::now();
  const auto result = WriteFileReplacing(cache, "new cache", 9, &why, {}, hooks);
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
  CHECK(SetFileAttributesW(cache.c_str(), FILE_ATTRIBUTE_NORMAL) != 0);
  CHECK(result == MoveResult::kFailed && why.find("(error 5)") != std::string::npos);
  CHECK(waited_ms == 600);
  CHECK(Read(cache) == "old cache" && CountTemps(folder) == 0);
  std::printf("  Read-only cache: %d ms of retry waits, %lld ms elapsed\n", waited_ms, static_cast<long long>(elapsed.count()));
}

void TestIsoWaitsForClosedTemporary(const fs::path& dir) {
  using namespace larecomp::iso_install;
  const auto root = dir / "iso-scanner";
  const auto target = root / "archive.bin";
  const std::string bytes = "complete archive";
  const std::array<IsoEntry, 1> entries{{{"archive.bin", 0, bytes.size()}}};
  HANDLE scanner = INVALID_HANDLE_VALUE;
  fs::path temporary;
  using Clock = std::chrono::steady_clock;
  Clock::time_point opened;
  std::chrono::milliseconds waited{0};
  const MoveHooks hooks{
      .wait = [&](int ms) {
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        waited += std::chrono::milliseconds(ms);
        // Hold the file for two seconds, as a background scanner might.
        if (scanner != INVALID_HANDLE_VALUE && waited >= std::chrono::seconds(2)) {
          CHECK(Read(temporary) == bytes);
          CHECK(!fs::exists(target));
          CHECK(CloseHandle(scanner) != 0);
          scanner = INVALID_HANDLE_VALUE;
        }
      },
      .after_temp_file_step = [&](TempFileStep step, std::ofstream&, const fs::path& temp) {
        if (step != TempFileStep::kClose) return;
        temporary = temp;
        scanner = HoldOpen(temp);
        CHECK(scanner != INVALID_HANDLE_VALUE);
        opened = Clock::now();
      },
  };
  std::atomic<uint64_t> copied{0};
  std::string error;
  int reads = 0;
  CHECK(ExtractIsoEntries(root, entries, [&](uint64_t offset, std::span<uint8_t> chunk) {
    ++reads;
    if (offset != 0 || chunk.size() != bytes.size()) return false;
    std::memcpy(chunk.data(), bytes.data(), chunk.size());
    return true;
  }, copied, {}, error, hooks));
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - opened);
  if (scanner != INVALID_HANDLE_VALUE) CloseHandle(scanner);
  CHECK(waited >= std::chrono::seconds(2) && elapsed >= std::chrono::seconds(2));
  CHECK(reads == 1 && copied == bytes.size());
  CHECK(Read(target) == bytes);
  CHECK(CountTemps(root) == 0);
  std::printf("  ISO publication with a held temporary: %lld ms\n", static_cast<long long>(elapsed.count()));
}
#endif

void TestInstallerUsesMarkerWriter() {
  // The installer needs an ISO, so pin its publication call inside the extraction callback.
  const auto source = Read(fs::path(__FILE__).parent_path() / "../isoinstaller/larecomp_iso_installer.cpp");
  const auto install = source.find("InstallWizardDialog::InstallCallback MakeIsoInstall(");
  const auto end = source.find("\n}", install);
  CHECK(install != std::string::npos && end != std::string::npos);
  if (end != std::string::npos) {
    const auto body = std::string_view(source).substr(install, end - install);
    CHECK(body.find("if (!iso_install::WriteRememberedInstallPath(") != std::string::npos);
  }
}

void TestRememberedInstallReadErrors(const fs::path& dir) {
  using namespace larecomp::iso_install;
  const auto folder = dir / "marker-read-errors";
  const auto marker = folder / kInstallPathFile;
  std::string why = "old error";
  CHECK(ReadRememberedInstallPath(folder, &why).empty());
  CHECK(why.empty());
  fs::create_directories(marker);
  CHECK(ReadRememberedInstallPath(folder, &why).empty());
  CHECK(why == "could not read the remembered install marker");
  CHECK(fs::remove(marker));
  const auto expect_refused = [&](const char* label, const std::string& bytes, std::string_view reason) {
    std::printf("  remembered marker: %s\n", label);
    Write(marker, bytes);
    fs::path path;
    bool threw = false;
    try {
      path = ReadRememberedInstallPath(folder, &why);
    } catch (const std::system_error& error) {
      std::printf("  reader threw std::system_error: %s\n", error.what());
      threw = true;
    }
    CHECK(!threw);
    CHECK(path.empty() && why == reason);
  };
  constexpr std::string_view no_path = "the remembered install marker has no usable path";
  constexpr std::string_view invalid_path = "the remembered install marker has an invalid path";
  constexpr std::string_view long_path = "the remembered install path is too long";
  expect_refused("empty file", {}, no_path);
  expect_refused("embedded NUL", std::string("before\0after", 12), no_path);
  expect_refused("invalid UTF-8 continuation", "C:\\Games\\Jo\xE3o", invalid_path);
  expect_refused("stray UTF-8 continuation", "\x80", invalid_path);
  expect_refused("overlong UTF-8", "\xC0\xAF", invalid_path);
  expect_refused("surrogate code point", "\xED\xA0\x80", invalid_path);
  expect_refused("out-of-range code point", "\xF4\x90\x80\x80", invalid_path);
  expect_refused("path beyond the platform limit", std::string(40000, 'x'), long_path);
  expect_refused("line beyond the read buffer", std::string(130000, 'x') + "\nGame", long_path);
  Write(marker, "\xED\xA0\x80");
  try {
    CHECK(ReadRememberedInstallPath(folder).empty());
  } catch (const std::system_error&) {
    CHECK(false);  // Reporting is optional, but path conversion must still be contained.
  }
  const auto game = dir / u8"Recovered \u8ECA \U00010348";
  CHECK(WriteRememberedInstallPath(folder, game, why));
  CHECK(ReadRememberedInstallPath(folder, &why) == game);
  CHECK(why.empty());
  const auto bytes = game.u8string();
  Write(marker, std::string(bytes.begin(), bytes.end()) + "\r\nignored second line");
  CHECK(ReadRememberedInstallPath(folder, &why) == game);
  CHECK(why.empty());
}

// Six writers with different whole files (two games with different pipeline records, say) replace one target: whoever is last wins, and the file is whole.
void TestRaceDifferentFiles(const fs::path& dir) {
  const fs::path folder = dir / "race_different";
  fs::create_directories(folder);
  const fs::path target = folder / "pipelines.cache";
  std::atomic<int> failed{0};
  std::vector<std::thread> pool;
  for (uint32_t t = 1; t <= 6; ++t) {
    pool.emplace_back([&, t] {
      for (uint32_t round = 0; round < 25; ++round) {
        const std::string bytes = MakeVersioned(t * 1000 + round, 30000 + size_t(t) * 777);
        std::string why;
        if (!Succeeded(WriteFileReplacing(target, bytes.data(), bytes.size(), &why))) {
          ++failed;
          std::printf("  race: a write failed: %s\n", why.c_str());
        }
      }
    });
  }
  for (std::thread& t : pool) t.join();
  CHECK(failed == 0);
  CHECK(CheckVersioned(Read(target)) != 0);  // one writer's whole file, not a mix
  CHECK(CountTemps(folder) == 0);
}

// Check the replacement reader with the same access a renamer can hold.
void TestReplaceReader(const fs::path& dir) {
  const fs::path target = dir / "replace_reader.bin";
  CHECK(ReadDuringReplace(target).result == ReadResult::kMissing);
  CHECK(ReadDuringReplace(dir).result == ReadResult::kError);
  const std::string expected = MakeVersioned(1, 50000);
  Write(target, expected);
#if defined(_WIN32)
  // Hold the same access as a renamer whose file is already visible. This makes the sharing conflict deterministic.
  const HANDLE renamer = CreateFileW(target.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                     nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  CHECK(renamer != INVALID_HANDLE_VALUE);
  if (renamer == INVALID_HANDLE_VALUE) return;
  const HANDLE without_delete_share = CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  const DWORD open_error = without_delete_share == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
  if (without_delete_share != INVALID_HANDLE_VALUE) CloseHandle(without_delete_share);
  CHECK(open_error == ERROR_SHARING_VIOLATION);
#endif
  const auto [result, bytes] = ReadDuringReplace(target);
  CHECK(result == ReadResult::kRead);
  CHECK(bytes == expected);
#if defined(_WIN32)
  CloseHandle(renamer);
#endif
}

// A reader that polls during replacement must always open a whole old or new file.
void TestReaderDuringReplace(const fs::path& dir) {
  const fs::path folder = dir / "reader";
  fs::create_directories(folder);
  const fs::path target = folder / "shared.pack";
  const std::string first = MakeVersioned(1, 50000);
  CHECK(Succeeded(WriteFileReplacing(target, first.data(), first.size(), nullptr)));

  std::atomic<bool> stop{false};
  std::atomic<int> whole{0};
  std::atomic<int> torn{0};
  std::atomic<int> gaps{0};
  std::atomic<int> read_errors{0};
  std::thread reader([&] {
    while (!stop.load()) {
      const auto [result, bytes] = ReadDuringReplace(target);
      if (result == ReadResult::kMissing) {
        ++gaps;
        continue;
      }
      if (result == ReadResult::kError) {
        ++read_errors;
        continue;
      }
      if (CheckVersioned(bytes) == 0) {
        ++torn;
      } else {
        ++whole;
      }
      std::this_thread::sleep_for(std::chrono::microseconds(300));
    }
  });
  std::atomic<int> in_place{0};
  std::atomic<int> lost{0};
  std::vector<std::thread> writers;
  for (uint32_t t = 0; t < 3; ++t) {
    writers.emplace_back([&, t] {
      for (uint32_t round = 0; round < 30; ++round) {
        const std::string bytes = MakeVersioned(100 + t * 100 + round, 40000 + size_t(round) * 500);
        if (Succeeded(WriteFileReplacing(target, bytes.data(), bytes.size(), nullptr))) {
          ++in_place;
        } else {
          ++lost;  // the file stayed busy through every try and held other bytes: the old file is still there
        }
      }
    });
  }
  for (std::thread& t : writers) t.join();
  stop = true;
  reader.join();
  CHECK(torn == 0);
  CHECK(gaps == 0);
  CHECK(read_errors == 0);
  CHECK(whole > 0);
  CHECK(in_place >= 1);
  CHECK(in_place + lost == 90);
  CHECK(CheckVersioned(Read(target)) != 0);
  CHECK(CountTemps(folder) == 0);
  std::printf("  reader: %d whole reads, %d torn, %d missing, %d I/O errors, %d writes in place, %d lost to a busy file\n",
              whole.load(), torn.load(), gaps.load(), read_errors.load(), in_place.load(), lost.load());
}

std::string Sealed(const std::string& blob) {
  std::string out(lf::kHeaderBytes, '\0');
  out += blob;
  lf::FillHeader(reinterpret_cast<uint8_t*>(out.data()), reinterpret_cast<const uint8_t*>(blob.data()), blob.size());
  return out;
}

lf::Opened OpenText(const std::string& file) { return lf::Open(reinterpret_cast<const uint8_t*>(file.data()), file.size()); }

// The Direct3D 12 library file's readers' check: sealed, legacy or damaged.
void TestLibraryFile() {
  const std::string blob = Bytes(100003, 41);  // not a multiple of 8: the hash's tail
  const std::string sealed = Sealed(blob);
  CHECK(sealed.size() == blob.size() + lf::kHeaderBytes);
  {
    const lf::Opened o = OpenText(sealed);
    CHECK(o.kind == lf::Kind::kSealed);
    CHECK(o.blob_size == blob.size());
    CHECK(o.blob == reinterpret_cast<const uint8_t*>(sealed.data()) + lf::kHeaderBytes);
    CHECK(o.blob && o.blob_size == blob.size() && std::memcmp(o.blob, blob.data(), blob.size()) == 0);
  }
  // an older build's file has no header: the whole file is the library, as it always was
  {
    const lf::Opened o = OpenText(blob);
    CHECK(o.kind == lf::Kind::kLegacy);
    CHECK(o.blob == reinterpret_cast<const uint8_t*>(blob.data()) && o.blob_size == blob.size());
  }
  CHECK(OpenText("abc").kind == lf::Kind::kLegacy);
  CHECK(OpenText("").kind == lf::Kind::kLegacy);

  // damaged: a file that was cut short (every length from the whole file down to nothing but the magic)
  CHECK(OpenText(sealed.substr(0, sealed.size() - 1)).kind == lf::Kind::kDamaged);
  CHECK(OpenText(sealed.substr(0, sealed.size() / 2)).kind == lf::Kind::kDamaged);
  CHECK(OpenText(sealed.substr(0, lf::kHeaderBytes)).kind == lf::Kind::kDamaged);       // the header only
  CHECK(OpenText(sealed.substr(0, lf::kHeaderBytes - 1)).kind == lf::Kind::kDamaged);   // a header cut short
  CHECK(OpenText(sealed.substr(0, 10)).kind == lf::Kind::kDamaged);
  CHECK(OpenText(sealed.substr(0, 8)).kind == lf::Kind::kDamaged);                      // the magic only
  CHECK(OpenText(sealed + "x").kind == lf::Kind::kDamaged);                             // a byte too many
  // damaged: one flipped byte in the library (first, middle, last), in the stored size, in the stored hash
  for (const size_t at : {lf::kHeaderBytes, lf::kHeaderBytes + blob.size() / 2, sealed.size() - 1, size_t(8), size_t(16), size_t(23)}) {
    std::string bad = sealed;
    bad[at] = char(bad[at] ^ 0x10);
    CHECK(OpenText(bad).kind == lf::Kind::kDamaged);
  }
  // damaged: the header of another file of the same length (the size matches, the hash does not)
  {
    const std::string other = Sealed(Bytes(100003, 42));
    CHECK(OpenText(other.substr(0, lf::kHeaderBytes) + blob).kind == lf::Kind::kDamaged);
    CHECK(OpenText(other).kind == lf::Kind::kSealed);
  }
  // an empty library is never written, and a header over none is not one
  CHECK(OpenText(Sealed("")).kind == lf::Kind::kDamaged);
  // every single flipped byte of a short library is noticed, whatever its length mod 8
  for (size_t n = 1; n <= 40; ++n) {
    const std::string small = Bytes(n, uint32_t(n));
    const std::string file = Sealed(small);
    CHECK(OpenText(file).kind == lf::Kind::kSealed);
    for (size_t i = 0; i < file.size(); ++i) {
      std::string bad = file;
      bad[i] = char(bad[i] ^ 0x01);
      // a flipped byte of the magic itself makes a file without a header: the older builds' way (the driver's own checks), the one case the header cannot catch
      CHECK(OpenText(bad).kind == (i < 8 ? lf::Kind::kLegacy : lf::Kind::kDamaged));
    }
  }
}

// The pipeline cache's record count is believed only when the file can hold that many records.
void TestRecordsFit() {
  using mcla::gpu::cache_file::RecordsFit;
  static_assert(RecordsFit(2, 10, 25));
  CHECK(RecordsFit(0, 100, 0));
  CHECK(RecordsFit(3, 100, 300));
  CHECK(RecordsFit(3, 100, 399));
  CHECK(!RecordsFit(4, 100, 399));
  CHECK(!RecordsFit(1, 100, 99));
  CHECK(!RecordsFit(0xFFFFFFFFull, 100, 5000));        // a damaged header
  CHECK(!RecordsFit(~uint64_t(0), 100, ~uint64_t(0)));  // no overflow
  CHECK(!RecordsFit(1, 0, 100));                        // a record of no size is no record
  CHECK(RecordsFit(0xFFFFFFFFull, 1, 0xFFFFFFFFull));
}

}  // namespace

int main(int argc, char** argv) {
  const fs::path dir = argc > 1 ? fs::path(argv[1]) : fs::temp_directory_path() / "larecomp_file_replace_test";
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir, ec);
  TestNames(dir);
  TestIsoExtractPublication(dir);
  TestIsoExtractSweepsInterruptedCopy(dir);
  TestIsoRefusesUnsafePathsBeforeSweeping(dir);
  TestIsoBusyMoveKeepsCompleteCopy(dir);
#if defined(_WIN32)
  TestReadOnlyCacheUsesShortBudget(dir);
  TestIsoWaitsForClosedTemporary(dir);
#endif
  TestSweep(dir);
  TestSame(dir);
  TestRetryRule();
  TestDecision(dir);
  TestCancel(dir);
  TestCancelRealClock(dir);
  TestFiles(dir);
  TestRace(dir);
  TestUniqueTempPath(dir);
  TestWriteFileReplacing(dir);
  TestMarkerWriteFailures(dir);
  TestRememberedInstallPath(dir);
  TestInstallerUsesMarkerWriter();
  TestRememberedInstallReadErrors(dir);
  TestRaceDifferentFiles(dir);
  TestReplaceReader(dir);
  TestReaderDuringReplace(dir);
  TestLibraryFile();
  TestRecordsFit();
  fs::remove_all(dir, ec);
  std::printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
