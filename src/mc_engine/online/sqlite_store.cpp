#include "sqlite_store.h"

#include <cstring>

namespace larecomp::online {

std::string SqlitePathUtf8(const std::filesystem::path& path) {
  const std::u8string u8 = path.u8string();
  return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

SqliteStatement::~SqliteStatement() { Finalize(); }

void SqliteStatement::Finalize() {
  if (stmt_) sqlite3_finalize(stmt_);
  stmt_ = nullptr;
  handle_ = nullptr;
}

void SqliteStatement::Reset() {
  if (stmt_) {
    sqlite3_reset(stmt_);
    sqlite3_clear_bindings(stmt_);
  }
}

bool SqliteStatement::Prepare(SqliteDb& db, const char* sql, std::string* error) {
  Finalize();
  handle_ = db.handle();
  if (sqlite3_prepare_v2(handle_, sql, -1, &stmt_, nullptr) != SQLITE_OK) {
    if (error) *error = sqlite3_errmsg(handle_);
    Finalize();
    return false;
  }
  return true;
}

bool SqliteStatement::BindInt(int index, int64_t value) {
  return stmt_ && sqlite3_bind_int64(stmt_, index, value) == SQLITE_OK;
}
bool SqliteStatement::BindDouble(int index, double value) {
  return stmt_ && sqlite3_bind_double(stmt_, index, value) == SQLITE_OK;
}
bool SqliteStatement::BindText(int index, const std::string& value) {
  return stmt_ && sqlite3_bind_text(stmt_, index, value.data(), static_cast<int>(value.size()),
                                    SQLITE_TRANSIENT) == SQLITE_OK;
}
bool SqliteStatement::BindBlob(int index, const void* data, size_t size) {
  if (!stmt_) return false;
  if (size == 0) return sqlite3_bind_zeroblob(stmt_, index, 0) == SQLITE_OK;
  return sqlite3_bind_blob(stmt_, index, data, static_cast<int>(size), SQLITE_TRANSIENT) == SQLITE_OK;
}
bool SqliteStatement::BindU64(int index, uint64_t value) {
  uint8_t bytes[8];
  for (int i = 0; i < 8; ++i) bytes[i] = static_cast<uint8_t>(value >> (i * 8));
  return BindBlob(index, bytes, sizeof(bytes));
}

bool SqliteStatement::Step(bool* ok, std::string* error) {
  *ok = false;
  if (!stmt_) return false;
  const int rc = sqlite3_step(stmt_);
  if (rc == SQLITE_ROW) {
    *ok = true;
    return true;
  }
  if (rc == SQLITE_DONE) return true;
  if (error) *error = sqlite3_errmsg(handle_);
  return false;
}

bool SqliteStatement::StepDone(std::string* error) {
  if (!stmt_) return false;
  const int rc = sqlite3_step(stmt_);
  if (rc == SQLITE_DONE) return true;
  if (error) *error = sqlite3_errmsg(handle_);
  return false;
}

bool SqliteStatement::IsNull(int column) const {
  return !stmt_ || sqlite3_column_type(stmt_, column) == SQLITE_NULL;
}
int64_t SqliteStatement::ColumnInt(int column) const {
  return stmt_ ? sqlite3_column_int64(stmt_, column) : 0;
}
uint64_t SqliteStatement::ColumnU64(int column) const {
  if (!stmt_ || sqlite3_column_type(stmt_, column) != SQLITE_BLOB ||
      sqlite3_column_bytes(stmt_, column) != 8) return 0;
  const auto* b = static_cast<const uint8_t*>(sqlite3_column_blob(stmt_, column));
  uint64_t value = 0;
  for (int i = 0; i < 8; ++i) value |= static_cast<uint64_t>(b[i]) << (i * 8);
  return value;
}
double SqliteStatement::ColumnDouble(int column) const {
  return stmt_ ? sqlite3_column_double(stmt_, column) : 0.0;
}
std::string SqliteStatement::ColumnText(int column) const {
  if (!stmt_) return {};
  const auto* p = reinterpret_cast<const char*>(sqlite3_column_text(stmt_, column));
  const int n = sqlite3_column_bytes(stmt_, column);
  return p && n > 0 ? std::string(p, static_cast<size_t>(n)) : std::string();
}
std::vector<uint8_t> SqliteStatement::ColumnBlob(int column) const {
  if (!stmt_) return {};
  const auto* p = static_cast<const uint8_t*>(sqlite3_column_blob(stmt_, column));
  const int n = sqlite3_column_bytes(stmt_, column);
  return p && n > 0 ? std::vector<uint8_t>(p, p + n) : std::vector<uint8_t>();
}

SqliteDb::~SqliteDb() { Close(); }

std::string SqliteDb::LastError() const {
  return db_ ? sqlite3_errmsg(db_) : std::string("database is not open");
}

void SqliteDb::Close() {
  if (db_) sqlite3_close(db_);
  db_ = nullptr;
}

bool SqliteDb::Open(const std::filesystem::path& path, bool wal, std::string* error) {
  Close();
  const std::string name = SqlitePathUtf8(path);
  const int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX;
  if (sqlite3_open_v2(name.c_str(), &db_, flags, nullptr) != SQLITE_OK) {
    if (error) *error = LastError();
    Close();
    return false;
  }
  sqlite3_busy_timeout(db_, 2000);
  const char* setup = wal
      ? "PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; PRAGMA foreign_keys=ON;"
      : "PRAGMA journal_mode=DELETE; PRAGMA synchronous=FULL; PRAGMA foreign_keys=ON;";
  if (!Exec(setup, error)) {
    Close();
    return false;
  }
  if (wal && !IntegrityCheck(error)) {
    Close();
    return false;
  }
  return true;
}

bool SqliteDb::Exec(const char* sql, std::string* error) {
  if (!db_) {
    if (error) *error = "database is not open";
    return false;
  }
  char* message = nullptr;
  const int rc = sqlite3_exec(db_, sql, nullptr, nullptr, &message);
  if (rc != SQLITE_OK) {
    if (error) *error = message ? message : sqlite3_errmsg(db_);
    sqlite3_free(message);
    return false;
  }
  return true;
}

bool SqliteDb::Prepare(SqliteStatement& statement, const char* sql, std::string* error) {
  return statement.Prepare(*this, sql, error);
}

bool SqliteDb::Begin(std::string* error) { return Exec("BEGIN IMMEDIATE;", error); }

bool SqliteDb::Commit(std::string* error) {
#ifdef LARECOMP_SQLITE_TEST
  int expected = 1;
  if (SqliteTestFailWriteCount().compare_exchange_strong(expected, 0)) {
    Rollback();
    if (error) *error = "injected write failure";
    return false;
  }
#endif
  if (!Exec("COMMIT;", error)) {
    Rollback();
    return false;
  }
  return true;
}

void SqliteDb::Rollback() {
  if (!db_) return;
  char* message = nullptr;
  sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, &message);
  sqlite3_free(message);
}

bool SqliteDb::IntegrityCheck(std::string* error) {
  SqliteStatement statement;
  if (!Prepare(statement, "PRAGMA integrity_check;", error)) return false;
  bool ok = true;
  std::string result;
  bool row = statement.Step(&ok, error);
  if (!row || !ok || statement.IsNull(0)) {
    if (error && error->empty()) *error = "integrity check did not return a row";
    return false;
  }
  result = statement.ColumnText(0);
  bool more = false;
  if (!statement.Step(&more, error)) return false;
  if (more) {
    if (error) *error = "integrity check reported more than one row";
    return false;
  }
  if (result != "ok") {
    if (error) *error = "integrity check: " + result;
    return false;
  }
  return true;
}

bool SqliteDb::Flush(std::string* error) {
  if (!Begin(error)) return false;
#ifdef LARECOMP_SQLITE_TEST
  int expected = 1;
  if (SqliteTestFailWriteCount().compare_exchange_strong(expected, 0)) {
    Rollback();
    if (error) *error = "injected write failure";
    return false;
  }
#endif
  if (!Exec("COMMIT;", error)) {
    Rollback();
    return false;
  }
  SqliteStatement statement;
  if (!Prepare(statement, "PRAGMA wal_checkpoint(TRUNCATE);", error)) return false;
  bool ok = true;
  bool row = statement.Step(&ok, error);
  if (!row || !ok) {
    if (error && error->empty()) *error = "checkpoint failed";
    return false;
  }
  const int busy = static_cast<int>(statement.ColumnInt(0));
  if (busy != 0) {
    if (error) *error = "checkpoint busy";
    return false;
  }
  return true;
}

}  // namespace larecomp::online
