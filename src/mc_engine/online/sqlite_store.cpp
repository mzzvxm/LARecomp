#include "sqlite_store.h"

#include <cstdio>
#include <cstring>

namespace larecomp::online {

namespace {

inline uint32_t Rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

}  // namespace

std::string Sha256Hex(const void* data, size_t size) {
  static constexpr uint32_t k[64] = {
      0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
      0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
      0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
      0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
      0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
      0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
      0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
      0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  std::vector<uint8_t> input(static_cast<const uint8_t*>(data),
                             static_cast<const uint8_t*>(data) + size);
  const uint64_t bit_length = static_cast<uint64_t>(size) * 8;
  input.push_back(0x80);
  while (input.size() % 64 != 56) input.push_back(0);
  for (int i = 7; i >= 0; --i) input.push_back(static_cast<uint8_t>(bit_length >> (i * 8)));
  for (size_t offset = 0; offset < input.size(); offset += 64) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
      w[i] = (static_cast<uint32_t>(input[offset + i * 4]) << 24) |
             (static_cast<uint32_t>(input[offset + i * 4 + 1]) << 16) |
             (static_cast<uint32_t>(input[offset + i * 4 + 2]) << 8) |
             static_cast<uint32_t>(input[offset + i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
      const uint32_t s0 = Rotr(w[i - 15], 7) ^ Rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const uint32_t s1 = Rotr(w[i - 2], 17) ^ Rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
      const uint32_t s1 = Rotr(e, 6) ^ Rotr(e, 11) ^ Rotr(e, 25);
      const uint32_t ch = (e & f) ^ (~e & g);
      const uint32_t t1 = hh + s1 + ch + k[i] + w[i];
      const uint32_t s0 = Rotr(a, 2) ^ Rotr(a, 13) ^ Rotr(a, 22);
      const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const uint32_t t2 = s0 + maj;
      hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
  }
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(64);
  for (uint32_t word : h) {
    for (int i = 7; i >= 0; --i) out.push_back(kHex[(word >> (i * 4)) & 0xf]);
  }
  return out;
}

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

bool SqliteDb::Open(const std::filesystem::path& path, bool wal, std::string* error,
                    bool quick_check) {
  Close();
  const std::string name = SqlitePathUtf8(path);
  const int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX;
  if (sqlite3_open_v2(name.c_str(), &db_, flags, nullptr) != SQLITE_OK) {
    if (error) *error = LastError();
    Close();
    return false;
  }
  sqlite3_busy_timeout(db_, 2000);
  if (wal && !IntegrityCheck(error, quick_check)) {
    Close();
    return false;
  }
  const char* setup = wal
      ? "PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; PRAGMA foreign_keys=ON;"
      : "PRAGMA journal_mode=DELETE; PRAGMA synchronous=FULL; PRAGMA foreign_keys=ON;";
  if (!Exec(setup, error)) {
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
  int remaining = SqliteTestFailWriteCount().load();
  if (remaining > 0) {
    while (remaining > 0 &&
           !SqliteTestFailWriteCount().compare_exchange_weak(remaining, remaining - 1)) {}
    if (remaining == 1) {
      Rollback();
      if (error) *error = "injected write failure";
      return false;
    }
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

bool SqliteDb::IntegrityCheck(std::string* error, bool quick) {
  SqliteStatement statement;
  std::string detail;
  if (!Prepare(statement, quick ? "PRAGMA quick_check;" : "PRAGMA integrity_check;", &detail)) {
    if (error) *error = "integrity check: " + detail;
    return false;
  }
  bool ok = true;
  std::string result;
  bool row = statement.Step(&ok, &detail);
  if (!row || !ok || statement.IsNull(0)) {
    if (error) *error = "integrity check: " + (detail.empty() ? std::string("did not return a row") : detail);
    return false;
  }
  result = statement.ColumnText(0);
  bool more = false;
  if (!statement.Step(&more, &detail)) {
    if (error) *error = "integrity check: " + detail;
    return false;
  }
  if (more) {
    if (error) *error = "integrity check: reported more than one row";
    return false;
  }
  if (result != "ok") {
    if (error) *error = "integrity check: " + result;
    return false;
  }
  return true;
}

bool SqliteDb::Flush(std::string* error, std::string* warning) {
  if (!Begin(error)) return false;
#ifdef LARECOMP_SQLITE_TEST
  int remaining = SqliteTestFailWriteCount().load();
  if (remaining > 0) {
    while (remaining > 0 &&
           !SqliteTestFailWriteCount().compare_exchange_weak(remaining, remaining - 1)) {}
    if (remaining == 1) {
      Rollback();
      if (error) *error = "injected write failure";
      return false;
    }
  }
#endif
  if (!Exec("COMMIT;", error)) {
    Rollback();
    return false;
  }
  SqliteStatement statement;
  std::string checkpoint_error;
  auto warn = [&](const std::string& message) {
    if (warning) *warning = message;
    else std::fprintf(stderr, "SQLite checkpoint skipped: %s\n", message.c_str());
  };
  if (!Prepare(statement, "PRAGMA wal_checkpoint(TRUNCATE);", &checkpoint_error)) {
    warn(checkpoint_error);
    return true;
  }
  bool ok = true;
  bool row = statement.Step(&ok, &checkpoint_error);
  if (!row || !ok) {
    warn(checkpoint_error.empty() ? "checkpoint failed" : checkpoint_error);
    return true;
  }
  const int busy = static_cast<int>(statement.ColumnInt(0));
  if (busy != 0) {
    warn("checkpoint busy");
    return true;
  }
  return true;
}

}  // namespace larecomp::online
