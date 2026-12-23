#pragma once
//
// Small prepared-statement wrapper around the vendored SQLite amalgamation.
// Server storage only: the game client compiles the stores without
// LARECOMP_RMR_SQLITE and keeps DurableWrite.
//

#include "../../../thirdparty/sqlite/sqlite3.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace larecomp::online {

#ifdef LARECOMP_SQLITE_TEST
// Test-only write failure injection for the durability tests.
inline std::atomic<int>& SqliteTestFailWriteCount() {
  static std::atomic<int> count{0};
  return count;
}
inline void SqliteTestFailNextWrite() { SqliteTestFailWriteCount().store(1); }
inline void SqliteTestFailAfterWrites(int writes) {
  SqliteTestFailWriteCount().store(writes);
}
inline void SqliteTestClearWriteFailure() { SqliteTestFailWriteCount().store(0); }
// Forces a tiny page cache so a child transaction spills uncommitted frames to
// the WAL before its pause marker; used only by the killed-child tests.
inline bool& SqliteTestSmallCache() {
  static bool enabled = false;
  return enabled;
}
#endif

class SqliteDb;

class SqliteStatement {
 public:
  SqliteStatement() = default;
  ~SqliteStatement();
  SqliteStatement(const SqliteStatement&) = delete;
  SqliteStatement& operator=(const SqliteStatement&) = delete;

  bool Prepare(SqliteDb& db, const char* sql, std::string* error = nullptr);
  void Finalize();
  void Reset();

  bool BindInt(int index, int64_t value);
  bool BindDouble(int index, double value);
  bool BindText(int index, const std::string& value);
  bool BindBlob(int index, const void* data, size_t size);
  bool BindU64(int index, uint64_t value);

  // True when a row is available, false at DONE; sets *ok to false on error.
  bool Step(bool* ok, std::string* error = nullptr);
  bool StepDone(std::string* error = nullptr);

  bool IsNull(int column) const;
  int64_t ColumnInt(int column) const;
  uint64_t ColumnU64(int column) const;
  double ColumnDouble(int column) const;
  std::string ColumnText(int column) const;
  std::vector<uint8_t> ColumnBlob(int column) const;

 private:
  sqlite3_stmt* stmt_ = nullptr;
  sqlite3* handle_ = nullptr;
};

class SqliteDb {
 public:
  SqliteDb() = default;
  ~SqliteDb();
  SqliteDb(const SqliteDb&) = delete;
  SqliteDb& operator=(const SqliteDb&) = delete;

  // Opens with WAL and synchronous=FULL (server storage), or rollback journal
  // for building an import file, and runs an integrity check on server opens.
  // quick_check leaves out comparing the indexes with their tables, which on
  // millions of rows is nearly all of the time a start takes.
  bool Open(const std::filesystem::path& path, bool wal, std::string* error = nullptr,
            bool quick_check = false);
  void Close();

  bool Exec(const char* sql, std::string* error = nullptr);
  bool Prepare(SqliteStatement& statement, const char* sql, std::string* error = nullptr);
  bool Begin(std::string* error = nullptr);
  bool Commit(std::string* error = nullptr);
  void Rollback();
  bool IntegrityCheck(std::string* error = nullptr, bool quick = false);
  // Folds the WAL into the main file and forces a write transaction; used at
  // SaveNow/shutdown so a read-only or locked store is reported like before.
  // A checkpoint refused by a reader is reported in *warning (or stderr) but
  // does not fail the flush: every earlier commit is already durable.
  bool Flush(std::string* error = nullptr, std::string* warning = nullptr);

  sqlite3* handle() const { return db_; }
  std::string LastError() const;

 private:
  sqlite3* db_ = nullptr;
};

std::string SqlitePathUtf8(const std::filesystem::path& path);
std::string Sha256Hex(const void* data, size_t size);

}  // namespace larecomp::online
