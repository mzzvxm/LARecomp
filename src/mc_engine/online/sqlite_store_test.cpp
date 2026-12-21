// Standalone wrapper check: WAL, durability pragmas, prepared statements,
// transactions, rollback and crash recovery. No game, no SDK.
#include "sqlite_store.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using larecomp::online::SqliteDb;
using larecomp::online::SqliteStatement;

namespace {

int g_failures = 0;
void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++g_failures;
  }
}

int64_t ScalarInt(SqliteDb& db, const char* sql) {
  SqliteStatement s;
  bool ok = false;
  if (!db.Prepare(s, sql) || !s.Step(&ok) || !ok) return -1;
  return s.ColumnInt(0);
}

std::string ScalarText(SqliteDb& db, const char* sql) {
  SqliteStatement s;
  bool ok = false;
  if (!db.Prepare(s, sql) || !s.Step(&ok) || !ok) return {};
  return s.ColumnText(0);
}

int CrashChild(const fs::path& db_path, const fs::path& marker) {
  SqliteDb db;
  std::string error;
  if (!db.Open(db_path, true, &error)) return 2;
  if (!db.Exec("PRAGMA cache_size=2;", &error)) return 3;
  if (!db.Begin(&error)) return 4;
  SqliteStatement insert;
  if (!db.Prepare(insert, "INSERT INTO churn(key, value) VALUES (?, ?);", &error)) return 5;
  for (int i = 0; i < 5; ++i) {
    insert.Reset();
    if (!insert.BindText(1, "base" + std::to_string(i)) || !insert.BindInt(2, i) ||
        !insert.StepDone(&error)) return 6;
  }
  if (!db.Commit(&error)) return 7;
  {
    std::error_code wal_ec;
    const fs::path wal_path = db_path.string() + "-wal";
    const uintmax_t baseline_size =
        fs::exists(wal_path, wal_ec) ? fs::file_size(wal_path, wal_ec) : 0;
    std::ofstream baseline(marker.string() + ".base", std::ios::binary);
    baseline << baseline_size << "\n";
  }
  if (!db.Begin(&error)) return 8;
  SqliteStatement spill;
  if (!db.Prepare(spill, "INSERT INTO churn(key, value, payload) VALUES (?, ?, ?);", &error))
    return 9;
  const std::string payload(8192, 'x');
  for (int i = 0; i < 150; ++i) {
    spill.Reset();
    if (!spill.BindText(1, "killed" + std::to_string(i)) || !spill.BindInt(2, i) ||
        !spill.BindText(3, payload) || !spill.StepDone(&error)) return 10;
  }
  std::ofstream out(marker, std::ios::binary);
  out << "files written\n";
  out.flush();
  out.close();
  std::this_thread::sleep_for(std::chrono::seconds(30));
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc == 4 && std::string(argv[1]) == "--crash-child")
    return CrashChild(argv[2], argv[3]);

  const fs::path root = fs::temp_directory_path() /
      ("larecomp_sqlite_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(root, ec);
  const fs::path db_path = root / "test.sqlite3";
  std::string error;

  {
    SqliteDb db;
    Check(db.Open(db_path, true, &error), "open WAL database");
    Check(ScalarText(db, "PRAGMA journal_mode;") == "wal", "journal mode is WAL");
    Check(ScalarInt(db, "PRAGMA synchronous;") == 2, "synchronous is FULL");
    Check(ScalarInt(db, "PRAGMA busy_timeout;") == 2000, "busy timeout is 2000 ms");
    Check(ScalarInt(db, "PRAGMA foreign_keys;") == 1, "foreign keys are on");
    Check(db.Exec("CREATE TABLE churn(key TEXT PRIMARY KEY, value INTEGER, payload TEXT);", &error),
          "create test table");
    Check(db.Begin(&error), "begin transaction");
    SqliteStatement insert;
    Check(db.Prepare(insert, "INSERT INTO churn(key, value) VALUES (?, ?);", &error) &&
              insert.BindText(1, "a") && insert.BindInt(2, 1) && insert.StepDone(&error),
          "prepared insert");
    Check(db.Commit(&error), "commit transaction");
    Check(ScalarInt(db, "SELECT value FROM churn WHERE key = 'a';") == 1, "committed row is present");

    insert.Reset();
    Check(db.Begin(&error), "begin rollback transaction");
    Check(insert.BindText(1, "rollback") && insert.BindInt(2, 2) && insert.StepDone(&error),
          "insert before rollback");
    db.Rollback();
    Check(ScalarInt(db, "SELECT COUNT(*) FROM churn WHERE key = 'rollback';") == 0,
          "rolled back row is absent");

    larecomp::online::SqliteTestFailNextWrite();
    insert.Reset();
    Check(db.Begin(&error) &&
              insert.BindText(1, "failed") && insert.BindInt(2, 3) && insert.StepDone(&error),
          "insert before injected failure");
    Check(!db.Commit(&error), "injected write failure reports failure");
    Check(ScalarInt(db, "SELECT COUNT(*) FROM churn WHERE key = 'failed';") == 0,
          "failed transaction rolls back");
    insert.Reset();
    Check(db.Begin(&error) &&
              insert.BindText(1, "later") && insert.BindInt(2, 4) && insert.StepDone(&error) &&
              db.Commit(&error),
          "later write succeeds after a failed one");
    Check(ScalarInt(db, "SELECT COUNT(*) FROM churn WHERE key = 'later';") == 1,
          "later row is present");
    Check(db.Flush(&error), "flush succeeds");
    Check(db.IntegrityCheck(&error), "integrity check passes");
    {
      SqliteDb reader;
      Check(reader.Open(db_path, true, &error), "open a second reader connection");
      Check(reader.Exec("BEGIN;", &error), "reader begins a snapshot");
      SqliteStatement held;
      bool row = false;
      Check(reader.Prepare(held, "SELECT COUNT(*) FROM churn;", &error) &&
                held.Step(&row, &error) && row,
            "reader holds a snapshot while a write commits");
      Check(db.Begin(&error), "writer begins with the reader held");
      SqliteStatement insert;
      Check(db.Prepare(insert, "INSERT INTO churn(key, value) VALUES ('held', 6);", &error) &&
                insert.StepDone(&error) && db.Commit(&error),
            "writer commits while the reader holds its snapshot");
      std::string warning, flush_error;
      Check(db.Flush(&flush_error, &warning), "flush succeeds when checkpoint is refused by a reader");
      Check(warning.find("checkpoint") != std::string::npos,
            "a refused shutdown checkpoint is reported as a warning");
      held.Finalize();
      reader.Rollback();
      std::string second_warning;
      Check(db.Flush(&flush_error, &second_warning) && second_warning.empty(),
            "checkpoint succeeds after the reader leaves");
    }
  }

  // A child dies in the middle of a transaction. Reopen the same folder with
  // no cleanup: the uncommitted row is gone and the database is usable.
  const fs::path marker = root / "child.marker";
  const fs::path base_marker = marker.string() + ".base";
  const fs::path wal_path = db_path.string() + "-wal";
  uintmax_t baseline_wal = 0;
  bool wal_grew = false;
  auto check_wal = [&] {
    std::error_code wal_ec;
    if (!fs::exists(base_marker, wal_ec)) return false;
    if (!baseline_wal) {
      std::ifstream in(base_marker);
      in >> baseline_wal;
      if (!in || baseline_wal <= 32) return false;
    }
    wal_ec.clear();
    if (fs::exists(wal_path, wal_ec)) {
      const uintmax_t size = fs::file_size(wal_path, wal_ec);
      if (!wal_ec && size > baseline_wal + 65536) {
        wal_grew = true;
        return true;
      }
    }
    return false;
  };
  const char* exe = argv[0];
#ifdef _WIN32
  char module[MAX_PATH];
  const DWORD got = GetModuleFileNameA(nullptr, module, MAX_PATH);
  if (got > 0 && got < MAX_PATH) exe = module;
  std::string command = "\"" + std::string(exe) + "\" --crash-child \"" +
                        db_path.string() + "\" \"" + marker.string() + "\"";
  std::vector<char> command_line(command.begin(), command.end());
  command_line.push_back('\0');
  STARTUPINFOA startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  const bool started = CreateProcessA(nullptr, command_line.data(), nullptr, nullptr, FALSE,
                                      CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process) != 0;
  if (started) {
    for (int i = 0; i < 200 && !fs::exists(marker); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    for (int i = 0; i < 100 && !check_wal(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    TerminateProcess(process.hProcess, 1);
    WaitForSingleObject(process.hProcess, 5000);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
  }
#else
  const pid_t child = fork();
  bool started = child >= 0;
  if (child == 0) {
    execl(exe, exe, "--crash-child", db_path.c_str(), marker.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }
  if (started) {
    for (int i = 0; i < 200 && !fs::exists(marker); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    for (int i = 0; i < 100 && !check_wal(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    kill(child, SIGKILL);
    int status = 0;
    waitpid(child, &status, 0);
  }
#endif
  Check(started && fs::exists(marker) && fs::exists(base_marker),
        "child committed its baseline and started the spilled transaction");
  Check(baseline_wal > 32 && wal_grew,
        "child transaction grew the WAL by more than 64 KiB past the baseline");
  {
    SqliteDb db;
    Check(db.Open(db_path, true, &error), "reopen after child was killed without cleanup");
    Check(db.IntegrityCheck(&error), "integrity check passes after child kill");
    Check(ScalarInt(db, "SELECT COUNT(*) FROM churn WHERE key LIKE 'base%';") == 5,
          "all five committed baseline rows survive the killed child");
    Check(ScalarInt(db, "SELECT COUNT(*) FROM churn WHERE key LIKE 'killed%';") == 0,
          "uncommitted child row is not present");
    Check(db.Begin(&error), "begin transaction after recovery");
    SqliteStatement insert;
    Check(db.Prepare(insert, "INSERT INTO churn(key, value) VALUES ('after', 5);", &error) &&
              insert.StepDone(&error) && db.Commit(&error),
          "write after recovery succeeds");
  }

  const fs::path corrupt = root / "corrupt.sqlite3";
  {
    std::ofstream out(corrupt, std::ios::binary);
    out << "this is not a sqlite database at all";
  }
  {
    SqliteDb db;
    std::string corrupt_error;
    Check(!db.Open(corrupt, true, &corrupt_error) &&
              corrupt_error.find("integrity check") != std::string::npos,
          "corrupt database is refused by the start integrity check");
  }
  const fs::path corrupt_pages = root / "corrupt_pages.sqlite3";
  {
    SqliteDb db;
    Check(db.Open(corrupt_pages, true, &error), "create database for corrupt-page test");
    Check(db.Exec("CREATE TABLE pages(id INTEGER PRIMARY KEY, body TEXT);", &error),
          "create pages table");
    Check(db.Exec("CREATE INDEX pages_body ON pages(body);", &error), "create pages index");
    Check(db.Begin(&error), "begin pages insert");
    SqliteStatement insert;
    Check(db.Prepare(insert, "INSERT INTO pages(id, body) VALUES (?, ?);", &error),
          "prepare pages insert");
    bool inserted = true;
    for (int i = 0; i < 10 && inserted; ++i) {
      insert.Reset();
      const std::string body = "indexed-body-" + std::to_string(i) + "-" + std::string(100, 'z');
      inserted = insert.BindInt(1, i) && insert.BindText(2, body) && insert.StepDone(&error);
    }
    Check(inserted && db.Commit(&error), "commit pages");
    Check(db.Flush(&error), "flush pages");
  }
  {
    std::vector<uint8_t> bytes;
    {
      std::ifstream in(corrupt_pages, std::ios::binary);
      bytes.assign(std::istreambuf_iterator<char>(in), {});
    }
    const std::string needle = "indexed-body-9-";
    size_t last = std::string::npos;
    for (size_t pos = 0;
         (pos = std::search(bytes.begin() + pos, bytes.end(), needle.begin(), needle.end()) -
                bytes.begin()) < bytes.size();) {
      last = pos;
      pos += needle.size();
    }
    Check(last != std::string::npos && last > 4096, "find index copy of a body string");
    if (last != std::string::npos) {
      bytes[last + needle.size() - 2] = '8';  // keep lengths valid, change one index key byte
      std::ofstream out(corrupt_pages, std::ios::binary | std::ios::trunc);
      out.write(reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
    }
  }
  {
    SqliteDb db;
    std::string page_error;
    const bool opened = db.Open(corrupt_pages, true, &page_error);
    Check(!opened && page_error.find("integrity check:") != std::string::npos &&
              page_error.find("not a database") == std::string::npos &&
              page_error.find("integrity check: ok") == std::string::npos &&
              page_error.find("missing from index") != std::string::npos,
          "damaged database page is refused by the integrity check result branch");
  }

  Check(larecomp::online::Sha256Hex("abc", 3) ==
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
        "SHA-256 helper matches the known vector");

  fs::remove_all(root, ec);
  std::printf("sqlite store: %d failure(s)\n", g_failures);
  return g_failures ? 1 : 0;
}
