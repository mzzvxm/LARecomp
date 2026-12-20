// Standalone wrapper check: WAL, durability pragmas, prepared statements,
// transactions, rollback and crash recovery. No game, no SDK.
#include "sqlite_store.h"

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
  if (!db.Begin(&error)) return 3;
  SqliteStatement insert;
  if (!db.Prepare(insert, "INSERT INTO churn(key) VALUES (?);", &error) ||
      !insert.BindText(1, "killed") || !insert.StepDone(&error)) return 4;
  std::ofstream out(marker, std::ios::binary);
  out << "in transaction\n";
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
    Check(db.Exec("CREATE TABLE churn(key TEXT PRIMARY KEY, value INTEGER);", &error),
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
  }

  // A child dies in the middle of a transaction. Reopen the same folder with
  // no cleanup: the uncommitted row is gone and the database is usable.
  const fs::path marker = root / "child.marker";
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
    kill(child, SIGKILL);
    int status = 0;
    waitpid(child, &status, 0);
  }
#endif
  Check(started && fs::exists(marker), "child started its uncommitted transaction");
  {
    SqliteDb db;
    Check(db.Open(db_path, true, &error), "reopen after child was killed without cleanup");
    Check(db.IntegrityCheck(&error), "integrity check passes after child kill");
    Check(ScalarInt(db, "SELECT COUNT(*) FROM churn WHERE key = 'killed';") == 0,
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
    Check(!db.Open(corrupt, true, &corrupt_error) && !corrupt_error.empty(),
          "corrupt database is refused by the start integrity check");
  }

  fs::remove_all(root, ec);
  std::printf("sqlite store: %d failure(s)\n", g_failures);
  return g_failures ? 1 : 0;
}
