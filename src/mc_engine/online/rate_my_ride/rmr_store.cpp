#include "rmr_store.h"

#include "../tournament_schedule.h"
#include "../durable_file.h"
#ifdef LARECOMP_RMR_SQLITE
#include "../sqlite_store.h"
#include "../../../../thirdparty/monocypher/monocypher.h"
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <limits>
#include <set>
#include <system_error>
#ifdef LARECOMP_RMR_SQLITE
#include <memory>
#ifdef LARECOMP_SQLITE_TEST
#include <thread>
#endif
#endif

namespace rmr {

namespace fs = std::filesystem;

namespace {

constexpr uint32_t kDbMagic = 0x44524D52;  // "RMRD"
constexpr uint32_t kDbVersion = 1;
constexpr uint32_t kMaxSeq = 0x00FFFFFF;    // ids are kIdTag | seq
constexpr size_t kMaxRandomCandidates = 32;
constexpr size_t kMaxPage = 50;

int64_t Now() { return static_cast<int64_t>(std::time(nullptr)); }

std::string Hex32(uint32_t v) {
  char b[16];
  std::snprintf(b, sizeof(b), "%08X", v);
  return b;
}

std::string Hex64(uint64_t v) {
  char b[24];
  std::snprintf(b, sizeof(b), "%016llX", static_cast<unsigned long long>(v));
  return b;
}

// The key a per-owner daily counter takes in the address_daily table.
std::string OwnerDailyKey(uint64_t owner) { return "o:" + Hex64(owner); }

bool IsJpeg(const std::vector<uint8_t>& d) {
  return d.size() >= 4 && d[0] == 0xFF && d[1] == 0xD8;
}

bool PlannedFilesBytes(const Request& req, uint64_t* bytes, std::string* why) {
  if (req.files.empty() || req.files[0].empty() || req.files[0].size() > kMaxCarBytes) {
    if (why) *why = "missing or oversized vehicle data";
    return false;
  }
  uint64_t total = req.files[0].size();
  for (size_t i = 1; i < req.files.size() && i < kMaxFiles; ++i) {
    const auto& d = req.files[i];
    if (d.empty() || d.size() > kMaxPhotoBytes || !IsJpeg(d)) break;
    total += d.size();
  }
  if (bytes) *bytes = total;
  return true;
}

bool ReadAll(const fs::path& path, std::vector<uint8_t>& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  f.seekg(0, std::ios::end);
  const std::streamoff size = f.tellg();
  if (size < 0) return false;
  f.seekg(0, std::ios::beg);
  out.resize(static_cast<size_t>(size));
  if (size > 0) f.read(reinterpret_cast<char*>(out.data()), size);
  return static_cast<bool>(f);
}

bool ReadDbReferencedFiles(const fs::path& path, std::set<uint32_t>* ids) {
  ids->clear();
  std::vector<uint8_t> bytes;
  if (!ReadAll(path, bytes)) return false;
  Reader rd(bytes.data(), bytes.size());
  uint32_t magic, version, next_record, next_file, count;
  if (!rd.U32(magic) || magic != kDbMagic || !rd.U32(version) || version != kDbVersion ||
      !rd.U32(next_record) || !rd.U32(next_file) || !rd.U32(count)) return false;
  auto add_files = [&](const Record& r) {
    for (uint32_t i = 0; i < r.file_count && i < kMaxFiles; ++i) ids->insert(r.file_ids[i]);
  };
  for (uint32_t i = 0; i < count; ++i) {
    Record r;
    if (!ReadRecord(rd, r)) return false;
    add_files(r);
  }
  uint32_t rated = 0;
  if (!rd.U32(rated)) return false;
  for (uint32_t i = 0; i < rated; ++i) {
    uint32_t id, count_raters;
    if (!rd.U32(id) || !rd.U32(count_raters)) return false;
    for (uint32_t j = 0; j < count_raters; ++j) {
      uint64_t owner;
      uint8_t rating;
      if (!rd.U64(owner) || !rd.U8(rating)) return false;
    }
  }
  return rd.AtEnd();
}

bool MoveOrphanAside(const fs::path& orphan_dir, const fs::path& path, std::string* error) {
  std::error_code ec;
  fs::create_directories(orphan_dir, ec);
  if (ec) {
    if (error) *error = "cannot create " + orphan_dir.string() + ": " + ec.message();
    return false;
  }
  const std::string name = path.filename().string();
  fs::path target = orphan_dir / name;
  if (fs::exists(target, ec)) {
    for (int i = 1; i < 10000; ++i) {
      fs::path candidate = orphan_dir / (name + "." + std::to_string(i));
      std::error_code exists_ec;
      if (!fs::exists(candidate, exists_ec) && !exists_ec) {
        target = candidate;
        break;
      }
    }
  } else if (ec) {
    if (error) *error = "cannot inspect " + target.string() + ": " + ec.message();
    return false;
  }
  fs::rename(path, target, ec);
  if (ec) {
    if (error) *error = "cannot move " + path.string() + " to " + target.string() + ": " + ec.message();
    return false;
  }
  larecomp::online::durable_detail::SyncDirectory(path);
  return true;
}

fs::path FindOrphanFile(const fs::path& orphan_dir, const std::string& filename) {
  std::error_code ec;
  if (!fs::is_directory(orphan_dir, ec) || ec) return {};
  struct Choice {
    fs::path path;
    int suffix = 0;
    fs::file_time_type mtime{};
  };
  std::vector<Choice> choices;
  for (fs::directory_iterator it(orphan_dir, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code file_ec;
    if (!it->is_regular_file(file_ec) || file_ec) continue;
    const std::string name = it->path().filename().string();
    std::string base = name;
    int suffix = 0;
    const auto dot = name.rfind('.');
    if (dot != std::string::npos && dot + 1 < name.size()) {
      const std::string tail = name.substr(dot + 1);
      char* end_ptr = nullptr;
      const unsigned long parsed = std::strtoul(tail.c_str(), &end_ptr, 10);
      if (end_ptr && *end_ptr == '\0' && parsed > 0 && parsed <= 100000 &&
          tail.find_first_not_of("0123456789") == std::string::npos) {
        base = name.substr(0, dot);
        suffix = static_cast<int>(parsed);
      }
    }
    if (base != filename) continue;
    std::error_code mtime_ec;
    const fs::file_time_type mtime = fs::last_write_time(it->path(), mtime_ec);
    if (mtime_ec) continue;
    choices.push_back(Choice{it->path(), suffix, mtime});
  }
  if (choices.empty()) return {};
  std::sort(choices.begin(), choices.end(), [](const Choice& a, const Choice& b) {
    if (a.mtime != b.mtime) return a.mtime < b.mtime;
    if (a.suffix != b.suffix) return a.suffix < b.suffix;
    return a.path.filename().string() < b.path.filename().string();
  });
  return choices.back().path;
}

#ifdef LARECOMP_RMR_SQLITE
std::string TokenKeyHexImpl(const Token& token) {
  std::array<uint8_t, 32> out{};
  crypto_blake2b(out.data(), out.size(), token.data(), token.size());
  static const char* kHex = "0123456789abcdef";
  std::string hex;
  hex.reserve(64);
  for (uint8_t b : out) {
    hex.push_back(kHex[b >> 4]);
    hex.push_back(kHex[b & 15]);
  }
  return hex;
}

constexpr const char* kRideDbSchema =
    "CREATE TABLE IF NOT EXISTS meta ("
    "  key TEXT PRIMARY KEY, value INTEGER NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS records ("
    "  id INTEGER PRIMARY KEY,"
    "  owner BLOB NOT NULL,"
    "  gamertag TEXT NOT NULL,"
    "  content INTEGER NOT NULL,"
    "  userdata BLOB NOT NULL,"
    "  created INTEGER NOT NULL,"
    "  updated INTEGER NOT NULL,"
    "  num_ratings INTEGER NOT NULL,"
    "  average REAL NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS ride_files ("
    "  record_id INTEGER NOT NULL REFERENCES records(id) ON DELETE CASCADE,"
    "  slot INTEGER NOT NULL,"
    "  file_id INTEGER NOT NULL,"
    "  file_size INTEGER NOT NULL,"
    "  PRIMARY KEY(record_id, slot)"
    ");"
    "CREATE INDEX IF NOT EXISTS ride_files_file_id ON ride_files(file_id);"
    "CREATE TABLE IF NOT EXISTS ratings ("
    "  record_id INTEGER NOT NULL REFERENCES records(id) ON DELETE CASCADE,"
    "  rater BLOB NOT NULL,"
    "  value INTEGER NOT NULL,"
    "  PRIMARY KEY(record_id, rater)"
    ");"
    "CREATE TABLE IF NOT EXISTS owner_pins ("
    "  owner TEXT PRIMARY KEY,"
    "  token_hash BLOB NOT NULL,"
    "  pinned_at INTEGER NOT NULL,"
    "  legacy INTEGER NOT NULL,"
    "  token_key TEXT NOT NULL DEFAULT ''"
    ");"
    "CREATE TABLE IF NOT EXISTS address_daily ("
    "  address TEXT NOT NULL,"
    "  day INTEGER NOT NULL,"
    "  new_rides INTEGER NOT NULL,"
    "  writes INTEGER NOT NULL,"
    "  ratings INTEGER NOT NULL DEFAULT 0,"
    "  PRIMARY KEY(address, day)"
    ");"
    "CREATE TABLE IF NOT EXISTS deleted_rides ("
    "  id INTEGER PRIMARY KEY,"
    "  owner BLOB NOT NULL,"
    "  gamertag TEXT NOT NULL,"
    "  content INTEGER NOT NULL,"
    "  userdata BLOB NOT NULL,"
    "  created INTEGER NOT NULL,"
    "  updated INTEGER NOT NULL,"
    "  num_ratings INTEGER NOT NULL,"
    "  average REAL NOT NULL,"
    "  deleted_at INTEGER NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS deleted_ride_files ("
    "  record_id INTEGER NOT NULL REFERENCES deleted_rides(id) ON DELETE CASCADE,"
    "  slot INTEGER NOT NULL,"
    "  file_id INTEGER NOT NULL,"
    "  file_size INTEGER NOT NULL,"
    "  PRIMARY KEY(record_id, slot)"
    ");"
    "CREATE TABLE IF NOT EXISTS deleted_ride_ratings ("
    "  record_id INTEGER NOT NULL REFERENCES deleted_rides(id) ON DELETE CASCADE,"
    "  rater BLOB NOT NULL,"
    "  value INTEGER NOT NULL,"
    "  PRIMARY KEY(record_id, rater)"
    ");"
    "INSERT OR IGNORE INTO meta(key, value) VALUES ('schema_version', 1);";

constexpr const char* kOwnerPinSchema =
    "CREATE TABLE IF NOT EXISTS owner_pins ("
    "  owner TEXT PRIMARY KEY,"
    "  token_hash BLOB NOT NULL,"
    "  pinned_at INTEGER NOT NULL,"
    "  legacy INTEGER NOT NULL,"
    "  token_key TEXT NOT NULL DEFAULT ''"
    ");";

constexpr const char* kStoreExtrasSchema =
    "CREATE TABLE IF NOT EXISTS address_daily ("
    "  address TEXT NOT NULL, day INTEGER NOT NULL,"
    "  new_rides INTEGER NOT NULL, writes INTEGER NOT NULL,"
    "  ratings INTEGER NOT NULL DEFAULT 0,"
    "  PRIMARY KEY(address, day));"
    "CREATE TABLE IF NOT EXISTS deleted_rides ("
    "  id INTEGER PRIMARY KEY, owner BLOB NOT NULL, gamertag TEXT NOT NULL,"
    "  content INTEGER NOT NULL, userdata BLOB NOT NULL,"
    "  created INTEGER NOT NULL, updated INTEGER NOT NULL,"
    "  num_ratings INTEGER NOT NULL, average REAL NOT NULL,"
    "  deleted_at INTEGER NOT NULL);"
    "CREATE TABLE IF NOT EXISTS deleted_ride_files ("
    "  record_id INTEGER NOT NULL REFERENCES deleted_rides(id) ON DELETE CASCADE,"
    "  slot INTEGER NOT NULL, file_id INTEGER NOT NULL, file_size INTEGER NOT NULL,"
    "  PRIMARY KEY(record_id, slot));"
    "CREATE TABLE IF NOT EXISTS deleted_ride_ratings ("
    "  record_id INTEGER NOT NULL REFERENCES deleted_rides(id) ON DELETE CASCADE,"
    "  rater BLOB NOT NULL, value INTEGER NOT NULL,"
    "  PRIMARY KEY(record_id, rater));";

constexpr const char kOwnerPinKey[] = "larecomp.rmr.owner-pin.v1";

bool EnsureAddressDailyRatings(larecomp::online::SqliteDb& db, std::string* error) {
  larecomp::online::SqliteStatement s;
  std::string detail;
  bool ok = false;
  if (!db.Prepare(s, "PRAGMA table_info(address_daily);", &detail)) {
    if (error) *error = "cannot inspect address counters: " + detail;
    return false;
  }
  for (;;) {
    if (!s.Step(&ok, &detail)) {
      if (error) *error = "cannot inspect address counters: " + detail;
      return false;
    }
    if (!ok) break;
    if (s.ColumnText(1) == "ratings") return true;
  }
  if (!db.Exec("ALTER TABLE address_daily ADD COLUMN ratings INTEGER NOT NULL DEFAULT 0;",
               &detail)) {
    if (error) *error = "cannot update address counters: " + detail;
    return false;
  }
  return true;
}

bool EnsureOwnerPinKey(larecomp::online::SqliteDb& db, std::string* error) {
  larecomp::online::SqliteStatement s;
  std::string detail;
  bool ok = false;
  if (!db.Prepare(s, "PRAGMA table_info(owner_pins);", &detail)) {
    if (error) *error = "cannot inspect owner pins: " + detail;
    return false;
  }
  for (;;) {
    if (!s.Step(&ok, &detail)) {
      if (error) *error = "cannot inspect owner pins: " + detail;
      return false;
    }
    if (!ok) break;
    if (s.ColumnText(1) == "token_key") return true;
  }
  if (!db.Exec("ALTER TABLE owner_pins ADD COLUMN token_key TEXT NOT NULL DEFAULT '';",
               &detail)) {
    if (error) *error = "cannot update owner pins: " + detail;
    return false;
  }
  return true;
}

bool OwnerFromHex(const std::string& text, uint64_t* out) {
  if (text.size() != 16 || !out) return false;
  uint64_t value = 0;
  for (char c : text) {
    unsigned digit = 0;
    if (c >= '0' && c <= '9') digit = static_cast<unsigned>(c - '0');
    else if (c >= 'A' && c <= 'F') digit = static_cast<unsigned>(c - 'A' + 10);
    else return false;
    value = (value << 4) | digit;
  }
  *out = value;
  return true;
}

bool SetMeta(larecomp::online::SqliteDb& db, const char* key, int64_t value, std::string* error) {
  larecomp::online::SqliteStatement s;
  if (!db.Prepare(s, "INSERT INTO meta(key, value) VALUES (?, ?)"
                     " ON CONFLICT(key) DO UPDATE SET value = excluded.value;", error))
    return false;
  if (!s.BindText(1, key) || !s.BindInt(2, value) || !s.StepDone(error)) {
    if (error && error->empty()) *error = db.LastError();
    return false;
  }
  return true;
}

bool SetMetaText(larecomp::online::SqliteDb& db, const std::string& key, const std::string& value,
                 std::string* error) {
  larecomp::online::SqliteStatement s;
  if (!db.Prepare(s, "INSERT INTO meta(key, value) VALUES (?, ?);", error) ||
      !s.BindText(1, key) || !s.BindText(2, value) || !s.StepDone(error)) {
    if (error && error->empty()) *error = db.LastError();
    return false;
  }
  return true;
}

// Reads a legacy metadata value; returns false when absent or on query error.
bool GetMetaText(larecomp::online::SqliteDb& db, const std::string& key, std::string* out) {
  larecomp::online::SqliteStatement s;
  bool ok = false;
  std::string detail;
  if (!db.Prepare(s, "SELECT value FROM meta WHERE key = ?;", &detail) ||
      !s.BindText(1, key) || !s.Step(&ok, &detail) || !ok) return false;
  const auto type = s.IsNull(0);
  if (type) return false;
  *out = s.ColumnText(0);
  return true;
}

bool InsertRide(larecomp::online::SqliteDb& db, const Record& r, std::string* error) {
  larecomp::online::SqliteStatement s;
  if (!db.Prepare(s,
      "INSERT INTO records(id, owner, gamertag, content, userdata, created, updated,"
      " num_ratings, average) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)"
      " ON CONFLICT(id) DO UPDATE SET owner=excluded.owner, gamertag=excluded.gamertag,"
      " content=excluded.content, userdata=excluded.userdata, created=excluded.created,"
      " updated=excluded.updated, num_ratings=excluded.num_ratings, average=excluded.average;",
      error)) return false;
  if (!s.BindInt(1, r.id) || !s.BindU64(2, r.owner) || !s.BindText(3, r.gamertag) ||
      !s.BindInt(4, r.content) || !s.BindBlob(5, r.userdata.data(), r.userdata.size()) ||
      !s.BindInt(6, r.created) || !s.BindInt(7, r.updated) ||
      !s.BindInt(8, r.num_ratings) || !s.BindDouble(9, r.average) ||
      !s.StepDone(error)) {
    if (error && error->empty()) *error = db.LastError();
    return false;
  }
  return true;
}

bool InsertRideFiles(larecomp::online::SqliteDb& db, const Record& r, std::string* error) {
  larecomp::online::SqliteStatement del;
  if (!db.Prepare(del, "DELETE FROM ride_files WHERE record_id = ?;", error) ||
      !del.BindInt(1, r.id) || !del.StepDone(error)) {
    if (error && error->empty()) *error = db.LastError();
    return false;
  }
  larecomp::online::SqliteStatement s;
  if (!db.Prepare(s,
      "INSERT INTO ride_files(record_id, slot, file_id, file_size) VALUES (?, ?, ?, ?);",
      error)) return false;
  for (uint32_t i = 0; i < r.file_count && i < kMaxFiles; ++i) {
    s.Reset();
    if (!s.BindInt(1, r.id) || !s.BindInt(2, i) || !s.BindInt(3, r.file_ids[i]) ||
        !s.BindInt(4, r.file_sizes[i]) || !s.StepDone(error)) {
      if (error && error->empty()) *error = db.LastError();
      return false;
    }
  }
  return true;
}

bool InsertRatings(larecomp::online::SqliteDb& db,
                   const std::map<uint32_t, std::map<uint64_t, uint8_t>>& ratings,
                   std::string* error) {
  larecomp::online::SqliteStatement s;
  if (!db.Prepare(s,
      "INSERT INTO ratings(record_id, rater, value) VALUES (?, ?, ?);", error)) return false;
  for (const auto& [record_id, raters] : ratings) {
    for (const auto& [rater, value] : raters) {
      s.Reset();
      if (!s.BindInt(1, record_id) || !s.BindU64(2, rater) || !s.BindInt(3, value) ||
          !s.StepDone(error)) {
        if (error && error->empty()) *error = db.LastError();
        return false;
      }
    }
  }
  return true;
}

bool RemoveSqliteSidecars(const fs::path& base) {
  std::error_code ec;
  bool ok = true;
  for (const char* suffix : {"-journal", "-wal", "-shm"}) {
    fs::remove(fs::path(base.string() + suffix), ec);
    if (ec) ok = false;
    ec.clear();
  }
  return ok;
}
#endif

}  // namespace

Store::Store(fs::path dir) : dir_(std::move(dir)), awards_(dir_) {
  std::random_device rd;
  rng_.seed((static_cast<uint64_t>(rd()) << 32) ^ rd() ^ static_cast<uint64_t>(Now()));
}

Store::~Store() {
#ifdef LARECOMP_RMR_SQLITE
  delete db_;
  db_ = nullptr;
#endif
}

#ifdef LARECOMP_RMR_SQLITE
std::string TokenKeyHex(const Token& token) { return TokenKeyHexImpl(token); }
#endif

bool Store::RideBannedLocked(const Record& r) const {
  const auto active = [&](int64_t until) {
    return until == 0 || until > ban_now_unix_;
  };
  if (ban_sets_.ride_bans) {
    if (ban_sets_.lookup_probe) ++*ban_sets_.lookup_probe;
    const auto it = ban_sets_.ride_bans->find(r.id);
    if (it != ban_sets_.ride_bans->end() && active(it->second)) return true;
  }
  if (ban_sets_.owner_bans) {
    if (ban_sets_.lookup_probe) ++*ban_sets_.lookup_probe;
    const auto it = ban_sets_.owner_bans->find(r.owner);
    if (it != ban_sets_.owner_bans->end() && active(it->second)) return true;
  }
  return false;
}

void Store::SetLimits(const Limits& limits) {
  std::lock_guard<std::mutex> lock(mutex_);
  limits_ = limits;
}

Store::Limits Store::limits() const {
  std::lock_guard<std::mutex> lock(const_cast<Store*>(this)->mutex_);
  return limits_;
}

void Store::SetClock(std::function<int64_t()> clock) {
  std::lock_guard<std::mutex> lock(mutex_);
  clock_ = std::move(clock);
}

int64_t Store::NowSec() const {
  return clock_ ? clock_() : Now();
}

uint64_t Store::UsageBytesLocked() const {
  uint64_t total = 0;
  for (const auto& r : records_)
    for (uint32_t i = 0; i < r.file_count && i < kMaxFiles; ++i)
      total += r.file_sizes[i];
  return total;
}

Store::Usage Store::usage() {
  std::lock_guard<std::mutex> lock(mutex_);
  Usage u;
  u.rides = records_.size();
  u.ride_bytes = ride_bytes_;
  u.max_rides = limits_.max_rides;
  u.max_ride_bytes = limits_.max_ride_bytes;
  u.quota_alert_percent = limits_.quota_alert_percent;
  const uint64_t percent = limits_.quota_alert_percent;
  const bool rides_alert = limits_.max_rides &&
      u.rides * 100 >= limits_.max_rides * percent;
  const bool bytes_alert = limits_.max_ride_bytes &&
      u.ride_bytes * 100 >= limits_.max_ride_bytes * percent;
  u.quota_alert = rides_alert || bytes_alert;
  return u;
}

void Store::CheckQuotaAlertLocked(std::string* log) {
  const uint64_t percent = limits_.quota_alert_percent;
  const bool rides_alert = limits_.max_rides &&
      records_.size() * 100 >= limits_.max_rides * percent;
  const bool bytes_alert = limits_.max_ride_bytes &&
      ride_bytes_ * 100 >= limits_.max_ride_bytes * percent;
  const bool over = rides_alert || bytes_alert;
  if (over && !quota_alert_latched_) {
    quota_alert_latched_ = true;
    if (log) *log += " quota alert";
    std::fprintf(stderr, "Rate My Ride: quota alert (%llu rides, %llu bytes)\n",
                 static_cast<unsigned long long>(records_.size()),
                 static_cast<unsigned long long>(ride_bytes_));
  } else if (!over) {
    quota_alert_latched_ = false;
  }
}

void Store::PruneAddressDailyLocked(int64_t day) {
#ifdef LARECOMP_RMR_SQLITE
  if (!db_ || last_prune_day_ == day) return;
  larecomp::online::SqliteStatement s;
  std::string detail;
  if (db_->Prepare(s, "DELETE FROM address_daily WHERE day < ?;", &detail) &&
      s.BindInt(1, day - 7) && s.StepDone(&detail)) {
    last_prune_day_ = day;
  }
#else
  (void)day;
#endif
}

Response Store::AddressLimitRefusal(const std::string& address, uint64_t owner, bool new_ride,
                                    bool count_write, bool count_rating, int64_t day,
                                    std::string& log) {
  Response resp;
  if (address.empty()) return resp;
#ifdef LARECOMP_RMR_SQLITE
  if (!db_) return resp;
  PruneAddressDailyLocked(day);
  struct Counts {
    int64_t new_rides = 0, writes = 0, ratings = 0;
  };
  // The address row and the owner row share the address_daily table: an owner
  // row is keyed "o:<owner hex>", which no address can spell.
  auto counts_for = [&](const std::string& key) {
    Counts c;
    larecomp::online::SqliteStatement s;
    bool ok = false;
    std::string detail;
    if (db_->Prepare(s,
        "SELECT new_rides, writes, ratings FROM address_daily WHERE address = ? AND day = ?;",
        &detail) && s.BindText(1, key) && s.BindInt(2, day) &&
        s.Step(&ok, &detail) && ok) {
      c.new_rides = s.ColumnInt(0);
      c.writes = s.ColumnInt(1);
      c.ratings = s.ColumnInt(2);
    }
    return c;
  };
  const Counts at_address = counts_for(address);
  const Counts at_owner = counts_for(OwnerDailyKey(owner));
  if (limits_.new_rides_per_address_day &&
      new_ride && at_address.new_rides + 1 > limits_.new_rides_per_address_day) {
    resp.err = kNotAllowed;
    log += " daily new-ride limit for address (refused)";
    return resp;
  }
  if (limits_.writes_per_address_day && count_write &&
      at_address.writes + 1 > limits_.writes_per_address_day) {
    resp.err = kNotAllowed;
    log += " daily write limit for address (refused)";
    return resp;
  }
  if (limits_.ratings_per_address_day && count_rating &&
      at_address.ratings + 1 > limits_.ratings_per_address_day) {
    resp.err = kNotAllowed;
    log += " daily rating/purchase limit for address (refused)";
    return resp;
  }
  if (limits_.new_rides_per_owner_day &&
      new_ride && at_owner.new_rides + 1 > limits_.new_rides_per_owner_day) {
    resp.err = kNotAllowed;
    log += " daily new-ride limit for owner (refused)";
    return resp;
  }
  if (limits_.writes_per_owner_day && count_write &&
      at_owner.writes + 1 > limits_.writes_per_owner_day) {
    resp.err = kNotAllowed;
    log += " daily write limit for owner (refused)";
    return resp;
  }
  if (limits_.ratings_per_owner_day && count_rating &&
      at_owner.ratings + 1 > limits_.ratings_per_owner_day) {
    resp.err = kNotAllowed;
    log += " daily rating/purchase limit for owner (refused)";
    return resp;
  }
#else
  (void)owner;
  (void)new_ride;
  (void)count_write;
  (void)count_rating;
  (void)day;
#endif
  return resp;
}

#ifdef LARECOMP_RMR_SQLITE
bool Store::BumpAddressCounters(larecomp::online::SqliteDb& db, const std::string& address,
                                uint64_t owner, int64_t day, bool new_ride, bool count_write,
                                bool count_rating, std::string* error) {
  if (address.empty()) return true;
  for (const std::string& key : {address, OwnerDailyKey(owner)}) {
    larecomp::online::SqliteStatement s;
    if (!db.Prepare(s,
        "INSERT INTO address_daily(address, day, new_rides, writes, ratings)"
        " VALUES (?, ?, ?, ?, ?)"
        " ON CONFLICT(address, day) DO UPDATE SET"
        " new_rides = new_rides + excluded.new_rides,"
        " writes = writes + excluded.writes,"
        " ratings = ratings + excluded.ratings;", error) ||
        !s.BindText(1, key) || !s.BindInt(2, day) || !s.BindInt(3, new_ride ? 1 : 0) ||
        !s.BindInt(4, count_write ? 1 : 0) || !s.BindInt(5, count_rating ? 1 : 0) ||
        !s.StepDone(error)) {
      if (error && error->empty()) *error = db.LastError();
      return false;
    }
  }
  return true;
}
#endif

void Store::AttachBoards(lb::Store* boards) {
  std::lock_guard<std::mutex> lock(mutex_);
  awards_.Attach(boards);
}

bool Store::Open(std::string* error) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::error_code ec;
  fs::create_directories(dir_ / "files", ec);
  if (ec) {
    if (error) *error = "cannot create " + (dir_ / "files").string() + ": " + ec.message();
    return false;
  }
#ifdef LARECOMP_RMR_SQLITE
  bool imported = false;
  if (!OpenSqlite(error, &imported)) return false;
  if (!RestoreOrphanedRecordFiles(error)) return false;
  if (!imported && !RemoveUnreferencedFiles(error)) return false;
#else
  if (!Load(error) || !RemoveUnreferencedFiles(error)) return false;
#endif
#ifdef LARECOMP_RMR_SQLITE
  // Server mode: tournament weeks/awards are imported/opened with startup so a
  // failed import or a changed legacy file refuses to start.
  if (!awards_.Open(error)) return false;
#else
  // Recover existing tournament files at startup without settling any week.
  // Keep a new store lazy so files supplied before its first tournament request
  // are loaded in the usual way.
  for (const char* name : {"tournament_weeks.txt", "tournament_weeks.txt.bak",
                           "tournament_awards.txt", "tournament_awards.txt.bak"}) {
    std::error_code exists_error;
    if (fs::exists(dir_ / name, exists_error) || exists_error) {
      awards_.RewardsFor(0, (std::numeric_limits<int64_t>::min)(), nullptr);
      break;
    }
  }
#endif
  ride_bytes_ = UsageBytesLocked();
  Changed();
  return true;
}

size_t Store::record_count() {
  std::lock_guard<std::mutex> lock(mutex_);
  return records_.size();
}

std::string Store::Summary() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (summary_revision_ == revision_) return summary_cache_;
  ++summary_builds_;
  size_t ratings = 0, rated = 0;
  for (const auto& [id, r] : ratings_) {
    ratings += r.size();
    rated += r.empty() ? 0 : 1;
  }
  summary_cache_ = std::to_string(records_.size()) + " rides, " + std::to_string(ratings) +
                   " ratings on " + std::to_string(rated) + " rides, " +
                   std::to_string(Ranked(kDefaultMinRanked).size()) + " ranked";
  summary_revision_ = revision_;
  return summary_cache_;
}

uint64_t Store::summary_builds() {
  std::lock_guard<std::mutex> lock(mutex_);
  return summary_builds_;
}

uint64_t Store::rank_builds() {
  std::lock_guard<std::mutex> lock(mutex_);
  return rank_builds_;
}

Record* Store::FindById(uint32_t id) {
  if (!id) return nullptr;
  for (auto& r : records_)
    if (r.id == id) return &r;
  return nullptr;
}

Record* Store::FindByOwner(uint64_t owner) {
  if (!owner) return nullptr;
  for (auto& r : records_)
    if (r.owner == owner) return &r;
  return nullptr;
}

std::vector<const Record*> Store::Ranked(uint32_t min_ratings) const {
  const uint32_t floor = std::max<uint32_t>(min_ratings, 1);
  std::vector<const Record*> out;
  for (const auto& r : records_)
    if (r.num_ratings >= floor && !RideBannedLocked(r)) out.push_back(&r);
  std::stable_sort(out.begin(), out.end(), [](const Record* a, const Record* b) {
    if (a->average != b->average) return a->average > b->average;
    if (a->num_ratings != b->num_ratings) return a->num_ratings > b->num_ratings;
    return a->id < b->id;
  });
  return out;
}

const Store::RankedCache& Store::RankedCached(uint32_t min_ratings, RankedCache& scratch) {
  if (cache_revision_ != revision_ || cache_ride_bans_ != ban_sets_.ride_bans ||
      cache_owner_bans_ != ban_sets_.owner_bans || cache_now_ != ban_now_unix_) {
    ranked_cache_.clear();
    cache_revision_ = revision_;
    cache_ride_bans_ = ban_sets_.ride_bans;
    cache_owner_bans_ = ban_sets_.owner_bans;
    cache_now_ = ban_now_unix_;
  }
  const uint32_t floor = std::max<uint32_t>(min_ratings, 1);
  auto it = ranked_cache_.find(floor);
  if (it != ranked_cache_.end()) return it->second;
  ++rank_builds_;
  RankedCache cache;
  cache.list = Ranked(floor);
  cache.rank_of.reserve(cache.list.size());
  for (size_t i = 0; i < cache.list.size(); ++i)
    cache.rank_of.emplace(cache.list[i]->id, static_cast<uint32_t>(i + 1));
  // Keep only the all-rides and standard game rankings.
  if (floor != 1 && floor != kDefaultMinRanked) {
    scratch = std::move(cache);
    return scratch;
  }
  return ranked_cache_.emplace(floor, std::move(cache)).first->second;
}

void Store::FillRanks(std::vector<Record>& out, uint32_t min_ratings) {
  RankedCache scratch;
  const RankedCache& ranked = RankedCached(min_ratings, scratch);
  for (auto& r : out) {
    auto it = ranked.rank_of.find(r.id);
    r.rank = it == ranked.rank_of.end() ? 0 : it->second;
  }
}

void Store::Recount(Record& r) {
  auto it = ratings_.find(r.id);
  r.num_ratings = 0;
  r.average = 0.0f;
  if (it == ratings_.end() || it->second.empty()) return;
  uint32_t sum = 0;
  for (const auto& [rater, v] : it->second) sum += v;
  r.num_ratings = static_cast<uint32_t>(it->second.size());
  r.average = static_cast<float>(sum) / static_cast<float>(r.num_ratings);
}

// ------------------------------------------------------------ files -------

bool Store::WriteFile(uint32_t id, const std::vector<uint8_t>& data, bool is_photo) {
  return larecomp::online::DurableWrite(dir_ / "files" / (Hex32(id) + (is_photo ? ".jpg" : ".car")), data);
}

bool Store::ReadFile(uint32_t id, std::vector<uint8_t>& data) {
  bool active = false;
  for (const auto& record : records_)
    for (uint32_t i = 0; i < record.file_count && i < kMaxFiles; ++i)
      if (record.file_ids[i] == id && !RideBannedLocked(record)) active = true;
  if (!active) return false;
  for (const char* ext : {".car", ".jpg"}) {
    const fs::path p = dir_ / "files" / (Hex32(id) + ext);
    std::error_code ec;
    if (fs::exists(p, ec)) return ReadAll(p, data);
  }
  for (const char* ext : {".car.bak", ".jpg.bak"}) {
    const fs::path p = dir_ / "files" / (Hex32(id) + ext);
    std::error_code ec;
    if (fs::exists(p, ec)) return ReadAll(p, data);
  }
  return false;
}

bool Store::RemoveUnreferencedFiles(std::string* error) {
  // With no records loaded (a missing or empty database), keep every ride file
  // where it is: a restore can bring the index back without matching files lost.
  if (records_.empty()) return true;
  std::set<uint32_t> active;
  for (const auto& r : records_)
    for (uint32_t i = 0; i < r.file_count && i < kMaxFiles; ++i) active.insert(r.file_ids[i]);

  std::error_code ec;
#ifdef LARECOMP_RMR_SQLITE
  // On the server the SQLite database is authoritative. Files the old server
  // (its untouched rmr.db/rmr.db.bak snapshot) still references are archived
  // rather than orphaned, and never pruned, so a rollback can still read them.
  std::set<uint32_t> legacy_ids;
  std::set<uint32_t> legacy_part;
  if (ReadDbReferencedFiles(dir_ / "rmr.db", &legacy_part))
    legacy_ids.insert(legacy_part.begin(), legacy_part.end());
  if (ReadDbReferencedFiles(dir_ / "rmr.db.bak", &legacy_part))
    legacy_ids.insert(legacy_part.begin(), legacy_part.end());
  fs::directory_iterator it(dir_ / "files", ec), end;
  while (!ec && it != end) {
    const fs::path path = it->path();
    const std::string name = path.filename().string();
    if (name.size() == 12 && (name.substr(8) == ".car" || name.substr(8) == ".jpg")) {
      char* after = nullptr;
      const auto number = std::strtoul(name.c_str(), &after, 16);
      const uint32_t id = static_cast<uint32_t>(number);
      if (after == name.c_str() + 8 && Hex32(id) == name.substr(0, 8) && !active.count(id)) {
        fs::path backup = path; backup += ".bak";
        const bool archived = fs::exists(backup, ec);
        if (ec) break;
        if (legacy_ids.count(id) && !archived) {
          fs::rename(path, backup, ec);
          if (!ec) larecomp::online::durable_detail::SyncDirectory(path);
          if (ec) break;
        } else if (!MoveOrphanAside(dir_ / "files.orphan", path, error)) {
          return false;
        }
      }
    }
    it.increment(ec);
  }
  if (ec) {
    if (error) *error = "cannot clean unreferenced ride files: " + ec.message();
    return false;
  }
  PruneArchivedFiles();
  return true;
#else
  const fs::path backup_db = dir_ / "rmr.db.bak";
  const bool have_backup = fs::exists(backup_db, ec);
  if (ec) {
    if (error) *error = "cannot inspect ride backup: " + ec.message();
    return false;
  }
  std::set<uint32_t> backup_ids;
  const bool backup_valid = have_backup && ReadDbReferencedFiles(backup_db, &backup_ids);
  fs::directory_iterator it(dir_ / "files", ec), end;
  while (!ec && it != end) {
    const fs::path path = it->path();
    const std::string name = path.filename().string();
    if (name.size() == 12 && (name.substr(8) == ".car" || name.substr(8) == ".jpg")) {
      char* after = nullptr;
      const auto number = std::strtoul(name.c_str(), &after, 16);
      const uint32_t id = static_cast<uint32_t>(number);
      if (after == name.c_str() + 8 && Hex32(id) == name.substr(0, 8) && !active.count(id)) {
        fs::path backup = path; backup += ".bak";
        const bool archived = have_backup && fs::exists(backup, ec);
        if (ec) break;
        if (backup_valid && backup_ids.count(id) && !archived) {
          // Keep the file the database backup still references for a restore.
          fs::rename(path, backup, ec);
          if (!ec) larecomp::online::durable_detail::SyncDirectory(path);
          if (ec) break;
        } else if (!MoveOrphanAside(dir_ / "files.orphan", path, error)) {
          return false;
        }
      }
    }
    it.increment(ec);
  }
  if (ec) {
    if (error) *error = "cannot clean unreferenced ride files: " + ec.message();
    return false;
  }
  if (backup_valid) PruneArchivedFiles();
  return true;
#endif
}

void Store::ArchiveFiles(const Record& r) {
  for (uint32_t i = 0; i < r.file_count && i < kMaxFiles; ++i) {
    for (const char* ext : {".car", ".jpg"}) {
      const fs::path path = dir_ / "files" / (Hex32(r.file_ids[i]) + ext);
      std::error_code ec;
      if (!fs::exists(path, ec) || ec) continue;
      fs::path backup = path; backup += ".bak";
      fs::rename(path, backup, ec);
      if (!ec) larecomp::online::durable_detail::SyncDirectory(path);
    }
  }
}

// A database backup can reference the files of the previous ride. Keep those
// files until a later database backup no longer references them.
void Store::PruneArchivedFiles() {
  std::set<uint32_t> keep;
#ifdef LARECOMP_RMR_SQLITE
  // Keep the current records and anything the old server's rmr.db or backup
  // still references (rollback safety); every other archived file is removed.
  std::set<uint32_t> legacy_part;
  if (ReadDbReferencedFiles(dir_ / "rmr.db", &legacy_part))
    keep.insert(legacy_part.begin(), legacy_part.end());
  if (ReadDbReferencedFiles(dir_ / "rmr.db.bak", &legacy_part))
    keep.insert(legacy_part.begin(), legacy_part.end());
  auto keep_files = [&](const Record& r) {
    for (uint32_t i = 0; i < r.file_count && i < kMaxFiles; ++i) keep.insert(r.file_ids[i]);
  };
  for (const auto& r : records_) keep_files(r);
#else
  if (!ReadDbReferencedFiles(dir_ / "rmr.db.bak", &keep)) return;
  auto keep_files = [&](const Record& r) {
    for (uint32_t i = 0; i < r.file_count && i < kMaxFiles; ++i) keep.insert(r.file_ids[i]);
  };
  for (const auto& r : records_) keep_files(r);
#endif
  std::error_code ec;
  fs::directory_iterator it(dir_ / "files", ec), end;
  while (!ec && it != end) {
    const std::string name = it->path().filename().string();
    if (name.size() == 16 && (name.substr(8) == ".car.bak" || name.substr(8) == ".jpg.bak")) {
      char* after = nullptr;
      const unsigned long number = std::strtoul(name.c_str(), &after, 16);
      const uint32_t id = static_cast<uint32_t>(number);
      if (after == name.c_str() + 8 && Hex32(id) == name.substr(0, 8) && !keep.count(id)) {
        std::error_code ignored;
        fs::remove(it->path(), ignored);
      }
    }
    it.increment(ec);
  }
}

void Store::DeleteFiles(const Record& r) {
  std::error_code ec;
  for (uint32_t i = 0; i < r.file_count && i < kMaxFiles; ++i) {
    for (const char* ext : {".car", ".jpg"})
      fs::remove(dir_ / "files" / (Hex32(r.file_ids[i]) + ext), ec);
  }
}

// File 0 (the car) is mandatory; photos are kept only while each one is a
// non-empty JPEG, because the game requires the listed files to be contiguous
// with non-zero ids and sizes.
bool Store::StoreFiles(const Request& req, Record& r, std::string* why) {
  if (req.files.empty() || req.files[0].empty() || req.files[0].size() > kMaxCarBytes) {
    if (why) *why = "missing or oversized vehicle data";
    return false;
  }
  r.file_count = 0;
  r.file_ids.fill(0);
  r.file_sizes.fill(0);
  for (size_t i = 0; i < req.files.size() && i < kMaxFiles; ++i) {
    const auto& d = req.files[i];
    if (i > 0 && (d.empty() || d.size() > kMaxPhotoBytes || !IsJpeg(d))) break;
    if (next_file_ > kMaxSeq) {
      DeleteFiles(r);
      if (why) *why = "file id space exhausted";
      return false;
    }
    const uint32_t id = kIdTag | next_file_++;
    if (!WriteFile(id, d, i > 0)) {
      DeleteFiles(r);
      if (why) *why = "cannot write " + Hex32(id);
      return false;
    }
    r.file_ids[r.file_count] = id;
    r.file_sizes[r.file_count] = static_cast<uint32_t>(d.size());
    ++r.file_count;
  }
  return true;
}

// ------------------------------------------------------------ index -------

bool Store::SaveNow() {
  std::lock_guard<std::mutex> lock(mutex_);
#ifdef LARECOMP_RMR_SQLITE
  if (!db_) return false;
  bool ok = true;
  std::string error;
  std::string warning;
  if (!db_->Flush(&error, &warning)) {
    std::fprintf(stderr, "Rate My Ride: cannot save SQLite database: %s\n", error.c_str());
    ok = false;
  } else if (!warning.empty()) {
    std::fprintf(stderr, "Rate My Ride: SQLite checkpoint skipped at shutdown: %s\n", warning.c_str());
  }
  std::string tournament_error, tournament_warning;
  if (!awards_.SaveNow(&tournament_error, &tournament_warning)) {
    std::fprintf(stderr, "Rate My Ride: cannot save tournament SQLite database: %s\n",
                 tournament_error.empty() ? "unknown error" : tournament_error.c_str());
    ok = false;
  } else if (!tournament_warning.empty()) {
    std::fprintf(stderr, "Rate My Ride: tournament SQLite checkpoint skipped at shutdown: %s\n",
                 tournament_warning.c_str());
  }
  return ok;
#else
  return Save();
#endif
}

bool Store::Save() {
  Writer w;
  w.U32(kDbMagic);
  w.U32(kDbVersion);
  w.U32(next_record_);
  w.U32(next_file_);
  w.U32(static_cast<uint32_t>(records_.size()));
  for (const auto& r : records_) WriteRecord(w, r);
  w.U32(static_cast<uint32_t>(ratings_.size()));
  for (const auto& [id, raters] : ratings_) {
    w.U32(id);
    w.U32(static_cast<uint32_t>(raters.size()));
    for (const auto& [rater, v] : raters) {
      w.U64(rater);
      w.U8(v);
    }
  }
  return larecomp::online::DurableWrite(dir_ / "rmr.db", w.buffer());
}

bool Store::Load(std::string* error) {
  records_.clear();
  ratings_.clear();
  Changed();
  next_record_ = next_file_ = 1;
  const fs::path path = dir_ / "rmr.db";
  const fs::path backup = dir_ / "rmr.db.bak";
  std::error_code ec;
  const bool exists = fs::exists(path, ec);
  if (ec) { if (error) *error = "cannot inspect " + path.string(); return false; }
  const bool backup_exists = fs::exists(backup, ec);
  if (ec) { if (error) *error = "cannot inspect " + backup.string(); return false; }
  if (!exists && !backup_exists) return true;
  std::vector<uint8_t> bytes;
  auto parse = [&](const fs::path& file) {
    records_.clear(); ratings_.clear(); next_record_ = next_file_ = 1;
    bytes.clear();
    if (!ReadAll(file, bytes)) return false;
    Reader rd(bytes.data(), bytes.size());
    uint32_t magic, version, nrec, nrated;
    bool ok = rd.U32(magic) && magic == kDbMagic && rd.U32(version) && version == kDbVersion &&
              rd.U32(next_record_) && rd.U32(next_file_) && rd.U32(nrec);
    for (uint32_t i = 0; ok && i < nrec; ++i) {
      Record r;
      ok = ReadRecord(rd, r);
      if (ok) records_.push_back(std::move(r));
    }
    ok = ok && rd.U32(nrated);
    for (uint32_t i = 0; ok && i < nrated; ++i) {
      uint32_t id, n;
      ok = rd.U32(id) && rd.U32(n);
      Ratings& raters = ratings_[id];
      for (uint32_t j = 0; ok && j < n; ++j) {
        uint64_t rater;
        uint8_t v;
        ok = rd.U64(rater) && rd.U8(v);
        if (ok) raters[rater] = v;
      }
    }
    if (!ok || !rd.AtEnd()) {
      records_.clear();
      ratings_.clear();
      return false;
    }
    for (auto& r : records_) Recount(r);
    return true;
  };
  if (exists && parse(path)) return true;
  if (!backup_exists || !parse(backup)) {
    if (error) *error = "cannot load " + path.string() + " or " + backup.string();
    return false;
  }
  // Restore before any new save can rotate the damaged primary into the backup.
  if (!larecomp::online::DurableWrite(path, bytes, false, false)) {
    if (error) *error = "cannot restore " + path.string() + " from " + backup.string();
    return false;
  }
  std::fprintf(stderr, "Rate My Ride: restored %s from %s\n", path.string().c_str(), backup.string().c_str());
  return true;
}

bool Store::SaveNew(const Record& r, const PinUpdate& pin, const WriteAccounting& acct) {
#ifdef LARECOMP_RMR_SQLITE
  save_error_.clear();
  if (!db_) { save_error_ = "database is not open"; return false; }
  std::string error;
  if (!db_->Begin(&error)) { save_error_ = error; return false; }
  if (!SetMeta(*db_, "next_record", next_record_, &error) ||
      !SetMeta(*db_, "next_file", next_file_, &error) ||
      !InsertRide(*db_, r, &error) || !InsertRideFiles(*db_, r, &error) ||
      (pin.needed && !InsertOwnerPin(*db_, r.owner, pin.hash, pin.pinned_at,
                                     pin.legacy, pin.key_hex, &error)) ||
      ((acct.count_write || acct.count_rating) &&
       !BumpAddressCounters(*db_, acct.address, acct.owner, acct.day, acct.new_ride,
                            acct.count_write, acct.count_rating, &error))) {
    db_->Rollback();
    save_error_ = error.empty() ? "SQLite write failed" : error;
    return false;
  }
  if (!db_->Commit(&error)) { save_error_ = error.empty() ? "SQLite commit failed" : error; return false; }
  return true;
#else
  (void)r;
  (void)pin;
  (void)acct;
  if (!Save()) { save_error_ = "cannot write rmr.db"; return false; }
  save_error_.clear();
  return true;
#endif
}

bool Store::SaveOverwrite(const Record& r, const PinUpdate& pin,
                          const WriteAccounting& acct) {
#ifdef LARECOMP_RMR_SQLITE
  save_error_.clear();
  if (!db_) { save_error_ = "database is not open"; return false; }
  std::string error;
  if (!db_->Begin(&error)) { save_error_ = error; return false; }
  larecomp::online::SqliteStatement clear_ratings;
  if (!SetMeta(*db_, "next_file", next_file_, &error) ||
      !InsertRide(*db_, r, &error) || !InsertRideFiles(*db_, r, &error) ||
      !db_->Prepare(clear_ratings, "DELETE FROM ratings WHERE record_id = ?;", &error) ||
      !clear_ratings.BindInt(1, r.id) || !clear_ratings.StepDone(&error) ||
      (pin.needed && !InsertOwnerPin(*db_, r.owner, pin.hash, pin.pinned_at,
                                     pin.legacy, pin.key_hex, &error)) ||
      ((acct.count_write || acct.count_rating) &&
       !BumpAddressCounters(*db_, acct.address, acct.owner, acct.day, false,
                            acct.count_write, acct.count_rating, &error))) {
    db_->Rollback();
    save_error_ = error.empty() ? "SQLite write failed" : error;
    return false;
  }
  if (!db_->Commit(&error)) { save_error_ = error.empty() ? "SQLite commit failed" : error; return false; }
  return true;
#else
  (void)r;
  (void)pin;
  (void)acct;
  if (!Save()) { save_error_ = "cannot write rmr.db"; return false; }
  save_error_.clear();
  return true;
#endif
}

bool Store::SaveRating(const Record& r, uint64_t rater, uint8_t value, const PinUpdate& pin,
                       const WriteAccounting& acct) {
#ifdef LARECOMP_RMR_SQLITE
  save_error_.clear();
  if (!db_) { save_error_ = "database is not open"; return false; }
  std::string error;
  if (!db_->Begin(&error)) { save_error_ = error; return false; }
  larecomp::online::SqliteStatement upsert;
  larecomp::online::SqliteStatement update;
  if (!db_->Prepare(upsert,
      "INSERT INTO ratings(record_id, rater, value) VALUES (?, ?, ?)"
      " ON CONFLICT(record_id, rater) DO UPDATE SET value = excluded.value;", &error) ||
      !upsert.BindInt(1, r.id) || !upsert.BindU64(2, rater) || !upsert.BindInt(3, value) ||
      !upsert.StepDone(&error) ||
      !db_->Prepare(update, "UPDATE records SET num_ratings = ?, average = ? WHERE id = ?;", &error) ||
      !update.BindInt(1, r.num_ratings) || !update.BindDouble(2, r.average) ||
      !update.BindInt(3, r.id) || !update.StepDone(&error) ||
      (pin.needed && !InsertOwnerPin(*db_, rater, pin.hash, pin.pinned_at,
                                     pin.legacy, pin.key_hex, &error)) ||
      ((acct.count_write || acct.count_rating) &&
       !BumpAddressCounters(*db_, acct.address, acct.owner, acct.day, false,
                            acct.count_write, acct.count_rating, &error))) {
    db_->Rollback();
    save_error_ = error.empty() ? "SQLite write failed" : error;
    return false;
  }
  if (!db_->Commit(&error)) { save_error_ = error.empty() ? "SQLite commit failed" : error; return false; }
  return true;
#else
  (void)r; (void)rater; (void)value;
  (void)pin;
  (void)acct;
  if (!Save()) { save_error_ = "cannot write rmr.db"; return false; }
  save_error_.clear();
  return true;
#endif
}

bool Store::SaveUserData(const Record& r, const PinUpdate& pin,
                         const WriteAccounting& acct) {
#ifdef LARECOMP_RMR_SQLITE
  save_error_.clear();
  if (!db_) { save_error_ = "database is not open"; return false; }
  std::string error;
  if (!db_->Begin(&error)) { save_error_ = error; return false; }
  larecomp::online::SqliteStatement update;
  if (!db_->Prepare(update, "UPDATE records SET userdata = ?, updated = ? WHERE id = ?;", &error) ||
      !update.BindBlob(1, r.userdata.data(), r.userdata.size()) ||
      !update.BindInt(2, r.updated) || !update.BindInt(3, r.id) ||
      !update.StepDone(&error) ||
      (pin.needed && !InsertOwnerPin(*db_, r.owner, pin.hash, pin.pinned_at,
                                     pin.legacy, pin.key_hex, &error)) ||
      ((acct.count_write || acct.count_rating) &&
       !BumpAddressCounters(*db_, acct.address, acct.owner, acct.day, false,
                            acct.count_write, acct.count_rating, &error))) {
    db_->Rollback();
    save_error_ = error.empty() ? "SQLite write failed" : error;
    return false;
  }
  if (!db_->Commit(&error)) { save_error_ = error.empty() ? "SQLite commit failed" : error; return false; }
  return true;
#else
  (void)r;
  (void)pin;
  (void)acct;
  if (!Save()) { save_error_ = "cannot write rmr.db"; return false; }
  save_error_.clear();
  return true;
#endif
}

#ifdef LARECOMP_RMR_SQLITE
std::array<uint8_t, 32> Store::TokenDigest(const Token& token) {
  std::array<uint8_t, 32> out{};
  crypto_blake2b_keyed(out.data(), out.size(),
                       reinterpret_cast<const uint8_t*>(kOwnerPinKey),
                       sizeof(kOwnerPinKey) - 1, token.data(), token.size());
  return out;
}

bool Store::LoadPins(std::string* error) {
  pins_.clear();
  pin_table_corrupt_ = false;
  larecomp::online::SqliteStatement s;
  std::string detail;
  bool ok = false;
  if (!db_->Prepare(s,
      "SELECT owner, token_hash, pinned_at, legacy, token_key FROM owner_pins;", &detail)) {
    if (error) *error = "cannot read owner pins: " + detail;
    return false;
  }
  for (;;) {
    if (!s.Step(&ok, &detail)) {
      if (error) *error = "cannot read owner pins: " + detail;
      return false;
    }
    if (!ok) break;
    const std::string owner_text = s.ColumnText(0);
    uint64_t owner = 0;
    if (!OwnerFromHex(owner_text, &owner)) {
      pin_table_corrupt_ = true;
      continue;
    }
    PinEntry entry;
    const std::vector<uint8_t> blob = s.ColumnBlob(1);
    if (blob.size() != entry.hash.size()) {
      entry.corrupt = true;
    } else {
      std::copy(blob.begin(), blob.end(), entry.hash.begin());
    }
    entry.legacy = s.ColumnInt(3) != 0;
    entry.key_hex = s.ColumnText(4);
    pins_[owner] = entry;
  }
  return true;
}

Store::PinCheck Store::CheckOwnerPin(uint64_t owner,
                                     const std::array<uint8_t, 32>& hash) const {
  if (pin_table_corrupt_) return PinCheck::kCorrupt;
  if (!db_) return PinCheck::kCorrupt;
  larecomp::online::SqliteStatement s;
  std::string detail;
  bool ok = false;
  if (!db_->Prepare(s, "SELECT token_hash FROM owner_pins WHERE owner = ?;", &detail) ||
      !s.BindText(1, Hex64(owner)) || !s.Step(&ok, &detail)) {
    return PinCheck::kCorrupt;
  }
  if (!ok) return PinCheck::kMissing;
  const std::vector<uint8_t> blob = s.ColumnBlob(0);
  if (blob.size() != hash.size()) return PinCheck::kCorrupt;
  std::array<uint8_t, 32> stored{};
  std::copy(blob.begin(), blob.end(), stored.begin());
  return stored == hash ? PinCheck::kMatch : PinCheck::kMismatch;
}

bool Store::InsertOwnerPin(larecomp::online::SqliteDb& db, uint64_t owner,
                           const std::array<uint8_t, 32>& hash, int64_t pinned_at,
                           bool legacy, const std::string& key_hex, std::string* error) {
  larecomp::online::SqliteStatement s;
  if (!db.Prepare(s,
      "INSERT INTO owner_pins(owner, token_hash, pinned_at, legacy, token_key)"
      " VALUES (?, ?, ?, ?, ?);", error) ||
      !s.BindText(1, Hex64(owner)) || !s.BindBlob(2, hash.data(), hash.size()) ||
      !s.BindInt(3, pinned_at) || !s.BindInt(4, legacy ? 1 : 0) ||
      !s.BindText(5, key_hex) ||
      !s.StepDone(error)) {
    if (error && error->empty()) *error = db.LastError();
    return false;
  }
  return true;
}

bool Store::SaveOwnerPin(uint64_t owner, const std::array<uint8_t, 32>& hash,
                         bool legacy, int64_t pinned_at, const std::string& key_hex,
                         std::string* error) {
  if (!db_) {
    if (error) *error = "database is not open";
    return false;
  }
  std::string detail;
  if (!db_->Begin(&detail)) {
    if (error) *error = detail;
    return false;
  }
  if (!InsertOwnerPin(*db_, owner, hash, pinned_at, legacy, key_hex, &detail)) {
    db_->Rollback();
    if (error) *error = detail.empty() ? "SQLite write failed" : detail;
    return false;
  }
  if (!db_->Commit(&detail)) {
    if (error) *error = detail.empty() ? "SQLite commit failed" : detail;
    return false;
  }
  PinEntry entry;
  entry.hash = hash;
  entry.key_hex = key_hex;
  entry.legacy = legacy;
  pins_[owner] = entry;
  return true;
}

bool Store::VerifyOwnerToken(uint64_t owner, const Token& token, bool legacy_row,
                             std::string* log_line) {
  std::lock_guard<std::mutex> lock(mutex_);
  const std::array<uint8_t, 32> hash = TokenDigest(token);
  const PinCheck check = CheckOwnerPin(owner, hash);
  if (check == PinCheck::kMismatch) {
    if (log_line) *log_line += " owner token mismatch (refused)";
    return false;
  }
  if (check == PinCheck::kCorrupt) {
    if (log_line) *log_line += " corrupt owner pin (refused)";
    return false;
  }
  if (check == PinCheck::kMatch) return true;
  std::string error;
  if (!SaveOwnerPin(owner, hash, legacy_row, NowSec(), TokenKeyHex(token), &error)) {
    if (log_line) *log_line += " pin write failed";
    return false;
  }
  if (log_line) *log_line += legacy_row ? " legacy owner pinned" : " owner pinned";
  return true;
}

bool Store::CheckOwnerToken(uint64_t owner, const Token& token, bool legacy_row,
                            std::string* log_line) {
  (void)legacy_row;
  std::lock_guard<std::mutex> lock(mutex_);
  const std::array<uint8_t, 32> hash = TokenDigest(token);
  const PinCheck check = CheckOwnerPin(owner, hash);
  if (check == PinCheck::kMismatch) {
    if (log_line) *log_line += " owner token mismatch (refused)";
    return false;
  }
  if (check == PinCheck::kCorrupt) {
    if (log_line) *log_line += " corrupt owner pin (refused)";
    return false;
  }
  return true;
}

bool Store::PinOwnerToken(uint64_t owner, const Token& token, bool legacy_row,
                          std::string* log_line) {
  std::lock_guard<std::mutex> lock(mutex_);
  const std::array<uint8_t, 32> hash = TokenDigest(token);
  const PinCheck check = CheckOwnerPin(owner, hash);
  if (check == PinCheck::kMismatch) {
    if (log_line) *log_line += " owner token mismatch (refused)";
    return false;
  }
  if (check == PinCheck::kCorrupt) {
    if (log_line) *log_line += " corrupt owner pin (refused)";
    return false;
  }
  if (check == PinCheck::kMatch) return true;
  std::string error;
  if (!SaveOwnerPin(owner, hash, legacy_row, NowSec(), TokenKeyHex(token), &error)) {
    if (log_line) *log_line += " pin write failed";
    return false;
  }
  if (log_line) *log_line += legacy_row ? " legacy owner pinned" : " owner pinned";
  return true;
}

bool LoadState(larecomp::online::SqliteDb& db, std::vector<Record>& records,
               std::map<uint32_t, std::map<uint64_t, uint8_t>>& ratings,
               uint32_t* next_record, uint32_t* next_file, std::string* error) {
  records.clear();
  ratings.clear();
  *next_record = *next_file = 1;
  std::string detail;
  auto read_meta = [&](const char* key, uint32_t* out) -> bool {
    larecomp::online::SqliteStatement s;
    bool ok = false;
    if (!db.Prepare(s, "SELECT value FROM meta WHERE key = ?;", &detail) ||
        !s.BindText(1, key) || !s.Step(&ok, &detail) || !ok) {
      if (error) *error = "cannot read meta " + std::string(key) + ": " + detail;
      return false;
    }
    *out = static_cast<uint32_t>(s.ColumnInt(0));
    return true;
  };
  if (!read_meta("next_record", next_record) || !read_meta("next_file", next_file)) return false;
  {
    larecomp::online::SqliteStatement s;
    bool ok = false;
    if (!db.Prepare(s,
        "SELECT id, owner, gamertag, content, userdata, created, updated, num_ratings, average"
        " FROM records ORDER BY id;", &detail)) {
      if (error) *error = "cannot read rides: " + detail;
      return false;
    }
    for (;;) {
      if (!s.Step(&ok, &detail)) {
        if (error) *error = "cannot read rides: " + detail;
        return false;
      }
      if (!ok) break;
      Record r;
      r.id = static_cast<uint32_t>(s.ColumnInt(0));
      r.owner = s.ColumnU64(1);
      r.gamertag = s.ColumnText(2);
      r.content = static_cast<uint8_t>(s.ColumnInt(3));
      r.userdata = s.ColumnBlob(4);
      r.created = s.ColumnInt(5);
      r.updated = s.ColumnInt(6);
      r.num_ratings = static_cast<uint32_t>(s.ColumnInt(7));
      r.average = static_cast<float>(s.ColumnDouble(8));
      larecomp::online::SqliteStatement files;
      bool fok = false;
      if (!db.Prepare(files,
          "SELECT slot, file_id, file_size FROM ride_files WHERE record_id = ? ORDER BY slot;",
          &detail) || !files.BindInt(1, r.id)) {
        if (error) *error = "cannot read ride files: " + detail;
        return false;
      }
      for (;;) {
        if (!files.Step(&fok, &detail)) {
          if (error) *error = "cannot read ride files: " + detail;
          return false;
        }
        if (!fok) break;
        const int slot = static_cast<int>(files.ColumnInt(0));
        if (slot < 0 || slot >= static_cast<int>(kMaxFiles)) {
          if (error) *error = "invalid ride file slot";
          return false;
        }
        r.file_ids[static_cast<size_t>(slot)] = static_cast<uint32_t>(files.ColumnInt(1));
        r.file_sizes[static_cast<size_t>(slot)] = static_cast<uint32_t>(files.ColumnInt(2));
        if (static_cast<uint32_t>(slot) + 1 > r.file_count) r.file_count = static_cast<uint32_t>(slot) + 1;
      }
      records.push_back(std::move(r));
    }
  }
  {
    larecomp::online::SqliteStatement s;
    bool ok = false;
    if (!db.Prepare(s, "SELECT record_id, rater, value FROM ratings;", &detail)) {
      if (error) *error = "cannot read ratings: " + detail;
      return false;
    }
    for (;;) {
      if (!s.Step(&ok, &detail)) {
        if (error) *error = "cannot read ratings: " + detail;
        return false;
      }
      if (!ok) break;
      const uint32_t id = static_cast<uint32_t>(s.ColumnInt(0));
      ratings[id][s.ColumnU64(1)] = static_cast<uint8_t>(s.ColumnInt(2));
    }
  }
  return true;
}

bool SameRide(const Record& a, const Record& b) {
  if (a.id != b.id || a.owner != b.owner || a.gamertag != b.gamertag ||
      a.content != b.content || a.userdata != b.userdata || a.created != b.created ||
      a.updated != b.updated || a.num_ratings != b.num_ratings || a.average != b.average ||
      a.file_count != b.file_count) return false;
  for (uint32_t i = 0; i < a.file_count && i < kMaxFiles; ++i)
    if (a.file_ids[i] != b.file_ids[i] || a.file_sizes[i] != b.file_sizes[i]) return false;
  return true;
}

bool Store::CreateSqliteFile(const fs::path& path, const std::vector<Record>& records,
                             const std::map<uint32_t, Ratings>& ratings, uint32_t next_record,
                             uint32_t next_file,
                             const std::map<std::string, std::string>& legacy_meta,
                             std::string* error) {
  const fs::path temp = path.string() + ".tmp";
  std::error_code ec;
  fs::remove(temp, ec);
  RemoveSqliteSidecars(temp);
  larecomp::online::SqliteDb db;
  auto fail = [&](const std::string& message) {
    db.Close();
    RemoveSqliteSidecars(temp);
    fs::remove(temp, ec);
    if (error) *error = message;
    return false;
  };
  {
    std::string detail;
    if (!db.Open(temp, false, &detail)) return fail("cannot create " + temp.string() + ": " + detail);
    if (!db.Exec(kRideDbSchema, &detail)) return fail("cannot create schema: " + detail);
    if (!db.Begin(&detail)) return fail("cannot begin import: " + detail);
    bool ok = SetMeta(db, "next_record", next_record, &detail) &&
              SetMeta(db, "next_file", next_file, &detail);
    for (const auto& [key, value] : legacy_meta)
      if (ok) ok = SetMetaText(db, key, value, &detail);
    for (size_t i = 0; ok && i < records.size(); ++i) ok = InsertRide(db, records[i], &detail);
    for (size_t i = 0; ok && i < records.size(); ++i) ok = InsertRideFiles(db, records[i], &detail);
    if (ok) ok = InsertRatings(db, ratings, &detail);
    if (!ok) {
      db.Rollback();
      return fail("cannot write import: " + detail);
    }
    if (!db.Commit(&detail)) return fail("cannot commit import: " + detail);

#ifdef LARECOMP_SQLITE_TEST
    if (TestCorruptImportVerify()) {
      std::string ignored;
      db.Exec("UPDATE records SET gamertag = gamertag || '-corrupt';", &ignored);
    }
#endif
    auto count = [&](const char* sql, int64_t* out) {
      larecomp::online::SqliteStatement s;
      if (!db.Prepare(s, sql, &detail) || !s.Step(&ok, &detail) || !ok) return false;
      *out = s.ColumnInt(0);
      return true;
    };
    int64_t record_count = 0, rating_count = 0, file_count = 0;
    size_t wanted_ratings = 0, wanted_files = 0;
    for (const auto& [id, raters] : ratings) {
      (void)id;
      wanted_ratings += raters.size();
    }
    for (const auto& r : records) wanted_files += r.file_count;
    if (!count("SELECT COUNT(*) FROM records;", &record_count) ||
        !count("SELECT COUNT(*) FROM ratings;", &rating_count) ||
        !count("SELECT COUNT(*) FROM ride_files;", &file_count)) {
      return fail("import verification query failed: " + detail);
    }
    int64_t meta_next_record = 0, meta_next_file = 0;
    {
      larecomp::online::SqliteStatement s;
      if (!db.Prepare(s, "SELECT value FROM meta WHERE key = 'next_record';", &detail) ||
          !s.Step(&ok, &detail) || !ok) return fail("import verification missing next_record");
      meta_next_record = s.ColumnInt(0);
      s.Finalize();
      if (!db.Prepare(s, "SELECT value FROM meta WHERE key = 'next_file';", &detail) ||
          !s.Step(&ok, &detail) || !ok) return fail("import verification missing next_file");
      meta_next_file = s.ColumnInt(0);
    }
    if (record_count != static_cast<int64_t>(records.size()) ||
        rating_count != static_cast<int64_t>(wanted_ratings) ||
        file_count != static_cast<int64_t>(wanted_files) ||
        meta_next_record != next_record || meta_next_file != next_file) {
      return fail("import verification count mismatch");
    }
    std::set<uint32_t> wanted_ids;
    for (const auto& r : records) wanted_ids.insert(r.id);
    std::set<uint32_t> got_ids;
    {
      larecomp::online::SqliteStatement s;
      if (!db.Prepare(s, "SELECT id FROM records;", &detail)) return fail("import verification ids: " + detail);
      for (;;) {
        if (!s.Step(&ok, &detail)) return fail("import verification ids: " + detail);
        if (!ok) break;
        got_ids.insert(static_cast<uint32_t>(s.ColumnInt(0)));
      }
    }
    if (got_ids != wanted_ids) return fail("import verification id set mismatch");

    // Field-by-field reload verification before the temporary file is renamed.
    std::vector<Record> loaded;
    std::map<uint32_t, Ratings> loaded_ratings;
    uint32_t loaded_next_record = 0, loaded_next_file = 0;
    if (!LoadState(db, loaded, loaded_ratings, &loaded_next_record, &loaded_next_file, &detail))
      return fail("import verification reload failed: " + detail);
    auto without_empty = [](const std::map<uint32_t, Ratings>& source) {
      std::map<uint32_t, Ratings> out;
      for (const auto& [id, raters] : source)
        if (!raters.empty()) out[id] = raters;
      return out;
    };
    if (loaded_next_record != next_record || loaded_next_file != next_file ||
        loaded.size() != records.size() || without_empty(loaded_ratings) != without_empty(ratings))
      return fail("import verification reload count mismatch");
    std::map<uint32_t, const Record*> wanted_records;
    for (const auto& r : records) wanted_records[r.id] = &r;
    for (const auto& loaded_record : loaded) {
      const auto it = wanted_records.find(loaded_record.id);
      if (it == wanted_records.end() || !SameRide(*it->second, loaded_record))
        return fail("import verification record fields mismatch");
    }
    db.Close();
  }
  RemoveSqliteSidecars(path);
  RemoveSqliteSidecars(temp);
  if (!larecomp::online::durable_detail::Replace(temp, path)) {
    return fail("cannot move import into " + path.string());
  }
  if (!larecomp::online::durable_detail::SyncDirectory(path)) {
    fs::remove(path, ec);
    return fail("cannot sync import directory");
  }
  return true;
}

bool Store::ParseLegacy(const fs::path& source,
                        std::vector<Record>& records,
                        std::map<uint32_t, Ratings>& ratings,
                        uint32_t& next_record, uint32_t& next_file,
                        std::string* error, bool* read_failed) const {
  if (read_failed) *read_failed = false;
  records.clear();
  ratings.clear();
  next_record = 1;
  next_file = 1;
#ifdef LARECOMP_SQLITE_TEST
  if (!TestUnreadableLegacyFile().empty() &&
      source.string() == TestUnreadableLegacyFile()) {
    if (error) *error = "cannot read " + source.string();
    if (read_failed) *read_failed = true;
    return false;
  }
#endif
  std::vector<uint8_t> bytes;
  if (!ReadAll(source, bytes)) {
    if (error) *error = "cannot read " + source.string();
    if (read_failed) *read_failed = true;
    return false;
  }
  Reader rd(bytes.data(), bytes.size());
  uint32_t magic = 0, version = 0, nrec = 0, nrated = 0;
  bool ok = rd.U32(magic) && magic == kDbMagic && rd.U32(version) && version == kDbVersion &&
            rd.U32(next_record) && rd.U32(next_file) && rd.U32(nrec);
  for (uint32_t i = 0; ok && i < nrec; ++i) {
    Record r;
    ok = ReadRecord(rd, r);
    if (ok) records.push_back(std::move(r));
  }
  std::set<uint32_t> record_ids;
  for (const auto& record : records) record_ids.insert(record.id);
  uint32_t skipped_ratings = 0, skipped_ids = 0;
  ok = ok && rd.U32(nrated);
  for (uint32_t i = 0; ok && i < nrated; ++i) {
    uint32_t id = 0, n = 0;
    ok = rd.U32(id) && rd.U32(n);
    std::vector<std::pair<uint64_t, uint8_t>> parsed;
    for (uint32_t j = 0; ok && j < n; ++j) {
      uint64_t rater = 0;
      uint8_t value = 0;
      ok = rd.U64(rater) && rd.U8(value);
      if (ok) parsed.emplace_back(rater, value);
    }
    if (!ok) break;
    if (!record_ids.count(id)) {
      skipped_ratings += n;
      if (n) ++skipped_ids;
      continue;
    }
    for (const auto& [rater, value] : parsed) ratings[id][rater] = value;
  }
  if (!ok || !rd.AtEnd()) {
    if (error) *error = "invalid legacy ride database";
    return false;
  }
  if (skipped_ratings || skipped_ids) {
    std::fprintf(stderr,
                 "Rate My Ride: skipped %u legacy rating(s) for %u record id(s) with no record during import\n",
                 skipped_ratings, skipped_ids);
  }
  return true;
}

bool Store::CheckLegacyUnchanged(std::string* error) {
  struct LegacyCheck {
    const char* name;
    const char* key;
  };
  static constexpr LegacyCheck kFiles[] = {
      {"rmr.db", "rmr_db"},
      {"rmr.db.bak", "rmr_db_bak"},
  };
  for (const auto& check : kFiles) {
    const fs::path path = dir_ / check.name;
    std::error_code ec;
    const bool exists = fs::exists(path, ec);
    if (ec) { if (error) *error = "cannot inspect " + path.string() + ": " + ec.message(); return false; }
    if (!exists) continue;
    std::vector<uint8_t> bytes;
    std::string expected_size, expected_hash;
    const std::string prefix = std::string("legacy_") + check.key;
    const bool have_meta = ReadAll(path, bytes) &&
        GetMetaText(*db_, prefix + "_size", &expected_size) &&
        GetMetaText(*db_, prefix + "_sha256", &expected_hash);
    const bool same = have_meta && expected_size == std::to_string(bytes.size()) &&
        expected_hash == larecomp::online::Sha256Hex(bytes.data(), bytes.size());
    if (!same) {
      if (error) {
        *error = std::string("legacy ") + check.name +
                 " differs from what rmr.sqlite3 was imported from; move rmr.sqlite3 aside to "
                 "import again, or move " + check.name + " aside to keep the SQLite data";
      }
      return false;
    }
  }
  return true;
}

bool Store::RestoreOrphanedRecordFiles(std::string* error) {
  if (records_.empty()) return true;
  std::error_code ec;
  struct OrphanChoice {
    fs::path path;
    int suffix = 0;
    fs::file_time_type mtime{};
  };
  std::map<std::string, std::vector<OrphanChoice>> orphans;
  const fs::path orphan_dir = dir_ / "files.orphan";
  if (fs::is_directory(orphan_dir, ec) && !ec) {
    for (fs::directory_iterator it(orphan_dir, ec), end; !ec && it != end; it.increment(ec)) {
      std::error_code file_ec;
      if (!it->is_regular_file(file_ec) || file_ec) continue;
      const std::string filename = it->path().filename().string();
      std::string base = filename;
      int suffix = 0;
      const auto dot = filename.rfind('.');
      if (dot != std::string::npos && dot + 1 < filename.size()) {
        const std::string tail = filename.substr(dot + 1);
        char* end_ptr = nullptr;
        const unsigned long parsed = std::strtoul(tail.c_str(), &end_ptr, 10);
        if (end_ptr && *end_ptr == '\0' && parsed > 0 && parsed <= 100000 &&
            tail.find_first_not_of("0123456789") == std::string::npos) {
          base = filename.substr(0, dot);
          suffix = static_cast<int>(parsed);
        }
      }
      std::error_code mtime_ec;
      const fs::file_time_type mtime = fs::last_write_time(it->path(), mtime_ec);
      if (mtime_ec) continue;
      orphans[base].push_back(OrphanChoice{it->path(), suffix, mtime});
    }
  }
  for (auto& [name, choices] : orphans) {
    (void)name;
    std::sort(choices.begin(), choices.end(), [](const OrphanChoice& a, const OrphanChoice& b) {
      if (a.mtime != b.mtime) return a.mtime < b.mtime;
      if (a.suffix != b.suffix) return a.suffix < b.suffix;
      return a.path.filename().string() < b.path.filename().string();
    });
  }
  for (const auto& record : records_) {
    for (uint32_t i = 0; i < record.file_count && i < kMaxFiles; ++i) {
      const std::string base = Hex32(record.file_ids[i]);
      for (const char* ext : {".car", ".jpg"}) {
        const fs::path active = dir_ / "files" / (base + ext);
        std::error_code exists_ec;
        if (fs::exists(active, exists_ec)) continue;
        auto found = orphans.find(base + ext);
        if (found == orphans.end() || found->second.empty()) continue;
        const fs::path orphan = found->second.back().path;
        fs::create_directories(dir_ / "files", ec);
        if (ec) {
          if (error) *error = "cannot create " + (dir_ / "files").string() + ": " + ec.message();
          return false;
        }
        fs::rename(orphan, active, ec);
        if (ec) {
          if (error) *error = "cannot restore " + active.string() + " from files.orphan: " + ec.message();
          return false;
        }
        found->second.pop_back();
        larecomp::online::durable_detail::SyncDirectory(active);
        std::fprintf(stderr, "Rate My Ride: restored %s from files.orphan for record %s\n",
                     active.filename().string().c_str(), Hex32(record.id).c_str());
      }
    }
  }
  return true;
}

bool Store::OpenSqlite(std::string* error, bool* imported) {
  if (imported) *imported = false;
  const fs::path db_path = dir_ / "rmr.sqlite3";
  const fs::path legacy = dir_ / "rmr.db";
  const fs::path backup = dir_ / "rmr.db.bak";
  std::error_code ec;
  const bool db_exists = fs::exists(db_path, ec);
  if (ec) {
    if (error) *error = "cannot inspect " + db_path.string() + ": " + ec.message();
    return false;
  }
  if (!db_exists) {
    const bool legacy_exists = fs::exists(legacy, ec);
    if (ec) { if (error) *error = "cannot inspect " + legacy.string(); return false; }
    const bool backup_exists = fs::exists(backup, ec);
    if (ec) { if (error) *error = "cannot inspect " + backup.string(); return false; }
    if (legacy_exists || backup_exists) {
      std::map<std::string, std::string> legacy_meta;
      auto add_meta = [&](const char* key, const fs::path& file) -> bool {
        std::vector<uint8_t> bytes;
        if (!ReadAll(file, bytes)) return false;
        legacy_meta[std::string("legacy_") + key + "_size"] = std::to_string(bytes.size());
        legacy_meta[std::string("legacy_") + key + "_sha256"] =
            larecomp::online::Sha256Hex(bytes.data(), bytes.size());
        return true;
      };
      if ((legacy_exists && !add_meta("rmr_db", legacy)) ||
          (backup_exists && !add_meta("rmr_db_bak", backup))) {
        if (error) *error = "cannot read legacy rmr.db files for import hashing";
        return false;
      }
      std::string first_error, second_error;
      std::vector<Record> records;
      std::map<uint32_t, Ratings> ratings;
      uint32_t next_record = 1, next_file = 1;
      bool parsed = false;
      bool used_backup = false;
      if (legacy_exists) {
        bool primary_read_failed = false;
        parsed = ParseLegacy(legacy, records, ratings, next_record, next_file,
                             &first_error, &primary_read_failed);
        if (!parsed && primary_read_failed) {
          if (error) *error = first_error;
          return false;
        }
      }
      if (!parsed && backup_exists) {
        parsed = ParseLegacy(backup, records, ratings, next_record, next_file, &second_error);
        if (parsed) used_backup = true;
      }
      if (!parsed) {
        std::string message = "cannot import ";
        if (legacy_exists && backup_exists) {
          message += legacy.string() + " (" + first_error + ") or " + backup.string() +
                     " (" + second_error + ")";
        } else if (backup_exists) {
          message += backup.string() + ": " + (second_error.empty() ? first_error : second_error);
        } else {
          message += legacy.string() + ": " + first_error;
        }
        if (error) *error = message;
        return false;
      }
      if (used_backup) {
        if (legacy_exists) {
          std::fprintf(stderr,
                       "Rate My Ride: imported rmr.db from rmr.db.bak after rmr.db could not be parsed\n");
        } else {
          std::fprintf(stderr,
                       "Rate My Ride: imported rmr.db from rmr.db.bak (rmr.db is missing)\n");
        }
      }
      if (!CreateSqliteFile(db_path, records, ratings, next_record, next_file,
                            legacy_meta, error)) {
        return false;
      }
      if (imported) *imported = true;
    } else {
      if (!CreateSqliteFile(db_path, {}, {}, 1, 1, {}, error)) return false;
    }
  }
  delete db_;
  db_ = new larecomp::online::SqliteDb();
  if (!db_->Open(db_path, true, error)) {
    delete db_;
    db_ = nullptr;
    return false;
  }
  if (!LoadSqlite(error)) {
    delete db_;
    db_ = nullptr;
    return false;
  }
  if (!db_->Exec(kStoreExtrasSchema, error) || !db_->Exec(kOwnerPinSchema, error) ||
      !EnsureAddressDailyRatings(*db_, error) || !EnsureOwnerPinKey(*db_, error) ||
      !LoadPins(error)) {
    delete db_;
    db_ = nullptr;
    return false;
  }
  last_prune_day_ = -1;
  PruneAddressDailyLocked(NowSec() / 86400);
  if (!CheckLegacyUnchanged(error)) {
    delete db_;
    db_ = nullptr;
    return false;
  }
  return true;
}

bool Store::LoadSqlite(std::string* error) {
  std::vector<Record> records;
  std::map<uint32_t, Ratings> ratings;
  uint32_t next_record = 1, next_file = 1;
  if (!LoadState(*db_, records, ratings, &next_record, &next_file, error)) return false;
  records_ = std::move(records);
  ratings_ = std::move(ratings);
  Changed();
  next_record_ = next_record;
  next_file_ = next_file;
  for (auto& r : records_) Recount(r);
  return true;
}
#endif

#ifndef LARECOMP_RMR_SQLITE
bool Store::VerifyOwnerToken(uint64_t owner, const Token& token, bool legacy_row,
                             std::string* log_line) {
  (void)owner;
  (void)token;
  (void)legacy_row;
  (void)log_line;
  return true;
}
bool Store::CheckOwnerToken(uint64_t owner, const Token& token, bool legacy_row,
                            std::string* log_line) {
  (void)owner;
  (void)token;
  (void)legacy_row;
  (void)log_line;
  return true;
}
bool Store::PinOwnerToken(uint64_t owner, const Token& token, bool legacy_row,
                          std::string* log_line) {
  (void)owner;
  (void)token;
  (void)legacy_row;
  (void)log_line;
  return true;
}
#endif

// ------------------------------------------------------------ writes ------

Response Store::Upload(const Request& req, uint64_t requester, std::string& log,
                       const std::string& address) {
  if (Record* existing = FindByOwner(requester))
    return Overwrite(req, requester, *existing, log, address);

  Response resp;
  PinUpdate pin;
#ifdef LARECOMP_RMR_SQLITE
  const std::array<uint8_t, 32> digest = TokenDigest(req.token);
  const PinCheck check = CheckOwnerPin(requester, digest);
  if (check == PinCheck::kMismatch) {
    resp.err = kNotAllowed;
    log += " owner token mismatch (refused)";
    return resp;
  }
  if (check == PinCheck::kCorrupt) {
    resp.err = kUnknown;
    log += " corrupt owner pin (refused)";
    return resp;
  }
  if (check == PinCheck::kMissing) {
    pin.needed = true;
    pin.legacy = false;
    pin.pinned_at = NowSec();
    pin.hash = digest;
    pin.key_hex = TokenKeyHex(req.token);
  }
#endif
  if (req.userdata.size() > kUserDataMax || next_record_ > kMaxSeq) {
    resp.err = kInvalidArgs;
    return resp;
  }
  uint64_t new_bytes = 0;
  std::string why;
  if (!PlannedFilesBytes(req, &new_bytes, &why)) {
    log += " rejected: " + why;
    resp.err = kInvalidArgs;
    return resp;
  }
  resp = AddressLimitRefusal(address, requester, true, true, false, NowSec() / 86400, log);
  if (resp.err != kOk) return resp;
  if ((limits_.max_rides && records_.size() >= limits_.max_rides) ||
      (limits_.max_ride_bytes && ride_bytes_ + new_bytes > limits_.max_ride_bytes)) {
    resp.err = kNotAllowed;
    log += " rejected: ride storage quota (refused)";
    return resp;
  }
  Record r;
  r.owner = requester;
  r.gamertag = SanitizeGamertag(req.gamertag);
  r.content = static_cast<uint8_t>(req.content & 31);
  r.userdata = req.userdata;
  const uint32_t old_next_file = next_file_;
  if (!StoreFiles(req, r, &why)) {
    next_file_ = old_next_file;
    log += " rejected: " + why;
    resp.err = kInvalidArgs;
    return resp;
  }
#ifdef LARECOMP_SQLITE_TEST
  if (!TestPauseAfterStoreFiles().empty()) {
    std::ofstream marker(TestPauseAfterStoreFiles(), std::ios::binary);
    marker << "files written\n";
    marker.flush();
    marker.close();
    std::this_thread::sleep_for(std::chrono::seconds(30));
  }
#endif
  r.id = kIdTag | next_record_++;
  r.created = r.updated = NowSec();
  records_.push_back(r);
  WriteAccounting acct;
  acct.address = address;
  acct.owner = requester;
  acct.day = NowSec() / 86400;
  acct.new_ride = true;
  acct.count_write = true;
  if (!SaveNew(r, pin, acct)) {
    records_.pop_back();
    --next_record_;
    next_file_ = old_next_file;
    DeleteFiles(r);
    resp.err = kUnknown;
    log += " (SAVE FAILED";
    if (!save_error_.empty()) log += ": " + save_error_;
    log += ")";
    return resp;
  }
  ride_bytes_ += new_bytes;
#ifdef LARECOMP_RMR_SQLITE
  if (pin.needed) {
    PinEntry entry;
    entry.hash = pin.hash;
    entry.key_hex = pin.key_hex;
    entry.legacy = pin.legacy;
    pins_[requester] = entry;
    log += " owner pinned";
  }
#endif
  CheckQuotaAlertLocked(&log);
  log += " -> new ride " + Hex32(r.id) + " '" + r.gamertag + "' files=" + std::to_string(r.file_count);
  resp.records.push_back(r);
  FillRanks(resp.records, kDefaultMinRanked);
  return resp;
}

Response Store::Overwrite(const Request& req, uint64_t requester, Record& r, std::string& log,
                          const std::string& address) {
  Response resp;
  if (RideBannedLocked(r)) {
    resp.err = kNotAllowed;
    log += " banned ride refused";
    return resp;
  }
  if (r.owner != requester || req.userdata.size() > kUserDataMax) {
    resp.err = kNotAllowed;
    return resp;
  }
  PinUpdate pin;
#ifdef LARECOMP_RMR_SQLITE
  const std::array<uint8_t, 32> digest = TokenDigest(req.token);
  const PinCheck check = CheckOwnerPin(requester, digest);
  if (check == PinCheck::kMismatch) {
    resp.err = kNotAllowed;
    log += " owner token mismatch (refused)";
    return resp;
  }
  if (check == PinCheck::kCorrupt) {
    resp.err = kUnknown;
    log += " corrupt owner pin (refused)";
    return resp;
  }
  if (check == PinCheck::kMissing) {
    pin.needed = true;
    pin.legacy = true;
    pin.pinned_at = NowSec();
    pin.hash = digest;
    pin.key_hex = TokenKeyHex(req.token);
  }
#endif
  uint64_t new_bytes = 0;
  std::string why;
  if (!PlannedFilesBytes(req, &new_bytes, &why)) {
    log += " rejected: " + why;
    resp.err = kInvalidArgs;
    return resp;
  }
  resp = AddressLimitRefusal(address, requester, false, true, false, NowSec() / 86400, log);
  if (resp.err != kOk) return resp;
  uint64_t old_bytes = 0;
  for (uint32_t i = 0; i < r.file_count && i < kMaxFiles; ++i) old_bytes += r.file_sizes[i];
  if (limits_.max_ride_bytes && new_bytes > old_bytes &&
      ride_bytes_ - old_bytes + new_bytes > limits_.max_ride_bytes) {
    resp.err = kNotAllowed;
    log += " rejected: ride storage quota (refused)";
    return resp;
  }
  Record nr = r;  // keeps id, owner and creation time
  nr.gamertag = SanitizeGamertag(req.gamertag);
  nr.content = static_cast<uint8_t>(req.content & 31);
  nr.userdata = req.userdata;
  // A new upload starts with no sales; keep paying out sales of the old ride
  // that the owner has not collected yet.
  if (r.userdata.size() >= kUdUsedBytes && nr.userdata.size() >= kUdUsedBytes) {
    const uint32_t owed = LoadBe32(&r.userdata[kUdPendingReward]) +
                          LoadBe32(&nr.userdata[kUdPendingReward]);
    StoreBe32(&nr.userdata[kUdPendingReward], owed);
  }
  const uint32_t old_next_file = next_file_;
  if (!StoreFiles(req, nr, &why)) {
    next_file_ = old_next_file;
    log += " rejected: " + why;
    resp.err = kInvalidArgs;
    return resp;
  }
  const Record old = r;
  const auto old_ratings = ratings_.find(r.id);
  const bool had_ratings = old_ratings != ratings_.end();
  const Ratings previous_ratings = had_ratings ? old_ratings->second : Ratings{};
  ratings_.erase(r.id);
  nr.num_ratings = 0;
  nr.average = 0.0f;
  nr.updated = NowSec();
  r = nr;
  WriteAccounting acct;
  acct.address = address;
  acct.owner = requester;
  acct.day = NowSec() / 86400;
  acct.new_ride = false;
  acct.count_write = true;
  if (!SaveOverwrite(r, pin, acct)) {
    r = old;
    if (had_ratings) ratings_[old.id] = previous_ratings;
    next_file_ = old_next_file;
    DeleteFiles(nr);
    resp.err = kUnknown;
    log += " (SAVE FAILED";
    if (!save_error_.empty()) log += ": " + save_error_;
    log += ")";
    return resp;
  }
  ride_bytes_ = ride_bytes_ - old_bytes + new_bytes;
#ifdef LARECOMP_RMR_SQLITE
  if (pin.needed) {
    PinEntry entry;
    entry.hash = pin.hash;
    entry.key_hex = pin.key_hex;
    entry.legacy = pin.legacy;
    pins_[requester] = entry;
    log += " legacy owner pinned";
  }
#endif
  CheckQuotaAlertLocked(&log);
  ArchiveFiles(old);
  PruneArchivedFiles();
  log += " -> replaced ride " + Hex32(r.id) + " '" + r.gamertag + "' files=" +
         std::to_string(r.file_count) + " (ratings reset)";
  resp.records.push_back(r);
  FillRanks(resp.records, kDefaultMinRanked);
  return resp;
}

bool Store::AdminDeleteRide(uint32_t id, std::string* log) {
  std::lock_guard<std::mutex> lock(mutex_);
  Changed();
#ifdef LARECOMP_RMR_SQLITE
  if (!db_) {
    if (log) *log = "database is not open";
    return false;
  }
  Record* found = FindById(id);
  if (!found) {
    if (log) *log = "ride not found";
    return false;
  }
  const Record old = *found;
  Ratings old_ratings;
  if (const auto it = ratings_.find(id); it != ratings_.end()) old_ratings = it->second;
  const fs::path active_dir = dir_ / "files";
  const fs::path deleted_dir = dir_ / "deleted" / "files";
  std::error_code ec;
  fs::create_directories(deleted_dir, ec);
  if (ec) {
    if (log) *log = "cannot create deleted files folder: " + ec.message();
    return false;
  }
  struct Moved {
    fs::path from;
    fs::path to;
  };
  std::vector<Moved> moved;
  auto move_back = [&]() {
    for (auto it = moved.rbegin(); it != moved.rend(); ++it) {
      std::error_code back_ec;
      fs::rename(it->to, it->from, back_ec);
    }
  };
  for (uint32_t i = 0; i < old.file_count && i < kMaxFiles; ++i) {
    const char* ext = i == 0 ? ".car" : ".jpg";
    const fs::path from = active_dir / (Hex32(old.file_ids[i]) + ext);
    const fs::path to = deleted_dir / (Hex32(old.file_ids[i]) + ext);
    if (!fs::exists(from)) continue;
    if (fs::exists(to)) {
      move_back();
      if (log) *log = "deleted file archive already exists";
      return false;
    }
    fs::rename(from, to, ec);
    if (ec) {
      move_back();
      if (log) *log = "cannot archive ride file: " + ec.message();
      return false;
    }
    moved.push_back({from, to});
  }
  std::string error;
  if (!db_->Begin(&error)) {
    move_back();
    if (log) *log = "cannot begin delete: " + error;
    return false;
  }
  auto fail = [&](const std::string& why) {
    db_->Rollback();
    move_back();
    if (log) *log = why;
    return false;
  };
  larecomp::online::SqliteStatement archive, file_ins, rating_ins;
  if (!db_->Prepare(archive,
      "INSERT INTO deleted_rides(id, owner, gamertag, content, userdata, created,"
      " updated, num_ratings, average, deleted_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?);",
      &error) ||
      !archive.BindInt(1, old.id) || !archive.BindU64(2, old.owner) ||
      !archive.BindText(3, old.gamertag) || !archive.BindInt(4, old.content) ||
      !archive.BindBlob(5, old.userdata.data(), old.userdata.size()) ||
      !archive.BindInt(6, old.created) || !archive.BindInt(7, old.updated) ||
      !archive.BindInt(8, old.num_ratings) || !archive.BindDouble(9, old.average) ||
      !archive.BindInt(10, NowSec()) || !archive.StepDone(&error)) {
    return fail("cannot archive ride: " + error);
  }
  if (!db_->Prepare(file_ins,
      "INSERT INTO deleted_ride_files(record_id, slot, file_id, file_size)"
      " VALUES (?, ?, ?, ?);", &error) ||
      !db_->Prepare(rating_ins,
      "INSERT INTO deleted_ride_ratings(record_id, rater, value) VALUES (?, ?, ?);",
      &error)) {
    return fail("cannot archive ride details: " + error);
  }
  for (uint32_t i = 0; i < old.file_count && i < kMaxFiles; ++i) {
    file_ins.Reset();
    if (!file_ins.BindInt(1, old.id) || !file_ins.BindInt(2, i) ||
        !file_ins.BindInt(3, old.file_ids[i]) || !file_ins.BindInt(4, old.file_sizes[i]) ||
        !file_ins.StepDone(&error))
      return fail("cannot archive ride files: " + error);
  }
  for (const auto& [rater, value] : old_ratings) {
    rating_ins.Reset();
    if (!rating_ins.BindInt(1, old.id) || !rating_ins.BindU64(2, rater) ||
        !rating_ins.BindInt(3, value) || !rating_ins.StepDone(&error))
      return fail("cannot archive ratings: " + error);
  }
  larecomp::online::SqliteStatement del_ratings, del_files, del_ride;
  if (!db_->Prepare(del_ratings, "DELETE FROM ratings WHERE record_id = ?;", &error) ||
      !del_ratings.BindInt(1, old.id) || !del_ratings.StepDone(&error) ||
      !db_->Prepare(del_files, "DELETE FROM ride_files WHERE record_id = ?;", &error) ||
      !del_files.BindInt(1, old.id) || !del_files.StepDone(&error) ||
      !db_->Prepare(del_ride, "DELETE FROM records WHERE id = ?;", &error) ||
      !del_ride.BindInt(1, old.id) || !del_ride.StepDone(&error))
    return fail("cannot delete ride row: " + error);
#ifdef LARECOMP_SQLITE_TEST
  if (auto hook = TestRmrAdminCommitHook()) hook();
#endif
  if (!db_->Commit(&error)) return fail("cannot commit delete: " + error);
  records_.erase(std::remove_if(records_.begin(), records_.end(),
                                [id](const Record& r) { return r.id == id; }),
                 records_.end());
  ratings_.erase(id);
  ride_bytes_ = UsageBytesLocked();
  std::string extra;
  CheckQuotaAlertLocked(&extra);
  if (log) *log = "deleted ride " + Hex32(id) + extra;
  return true;
#else
  (void)id;
  if (log) *log = "admin delete needs the SQLite server store";
  return false;
#endif
}

bool Store::AdminRestoreRide(uint32_t id, std::string* log) {
  std::lock_guard<std::mutex> lock(mutex_);
  Changed();
#ifdef LARECOMP_RMR_SQLITE
  if (!db_) {
    if (log) *log = "database is not open";
    return false;
  }
  if (FindById(id)) {
    if (log) *log = "ride is already active";
    return false;
  }
  std::string error;
  larecomp::online::SqliteStatement sel;
  bool ok = false;
  if (!db_->Prepare(sel,
      "SELECT owner, gamertag, content, userdata, created, updated, num_ratings, average"
      " FROM deleted_rides WHERE id = ?;", &error) ||
      !sel.BindInt(1, id) || !sel.Step(&ok, &error) || !ok) {
    if (log) *log = "deleted ride not found";
    return false;
  }
  Record r;
  r.id = id;
  r.owner = sel.ColumnU64(0);
  r.gamertag = sel.ColumnText(1);
  r.content = static_cast<uint8_t>(sel.ColumnInt(2));
  r.userdata = sel.ColumnBlob(3);
  r.created = sel.ColumnInt(4);
  r.updated = sel.ColumnInt(5);
  r.num_ratings = static_cast<uint32_t>(sel.ColumnInt(6));
  r.average = static_cast<float>(sel.ColumnDouble(7));
  if (FindByOwner(r.owner)) {
    if (log) *log = "owner already has an active ride";
    return false;
  }
  larecomp::online::SqliteStatement files;
  if (!db_->Prepare(files,
      "SELECT slot, file_id, file_size FROM deleted_ride_files WHERE record_id = ?"
      " ORDER BY slot;", &error) || !files.BindInt(1, id)) {
    if (log) *log = "cannot read deleted ride files: " + error;
    return false;
  }
  for (;;) {
    if (!files.Step(&ok, &error)) {
      if (log) *log = "cannot read deleted ride files: " + error;
      return false;
    }
    if (!ok) break;
    const int slot = static_cast<int>(files.ColumnInt(0));
    if (slot < 0 || slot >= static_cast<int>(kMaxFiles)) {
      if (log) *log = "deleted ride has an invalid file slot";
      return false;
    }
    r.file_ids[static_cast<size_t>(slot)] = static_cast<uint32_t>(files.ColumnInt(1));
    r.file_sizes[static_cast<size_t>(slot)] = static_cast<uint32_t>(files.ColumnInt(2));
    if (static_cast<uint32_t>(slot) + 1 > r.file_count)
      r.file_count = static_cast<uint32_t>(slot) + 1;
  }
  uint64_t archived_bytes = 0;
  for (uint32_t i = 0; i < r.file_count && i < kMaxFiles; ++i) archived_bytes += r.file_sizes[i];
  if ((limits_.max_rides && records_.size() >= limits_.max_rides) ||
      (limits_.max_ride_bytes && ride_bytes_ + archived_bytes > limits_.max_ride_bytes)) {
    if (log) *log = "restore refused by ride storage quota";
    return false;
  }
  Ratings archived_ratings;
  larecomp::online::SqliteStatement ratings;
  if (!db_->Prepare(ratings,
      "SELECT rater, value FROM deleted_ride_ratings WHERE record_id = ?;", &error) ||
      !ratings.BindInt(1, id)) {
    if (log) *log = "cannot read deleted ride ratings: " + error;
    return false;
  }
  for (;;) {
    if (!ratings.Step(&ok, &error)) {
      if (log) *log = "cannot read deleted ride ratings: " + error;
      return false;
    }
    if (!ok) break;
    archived_ratings[ratings.ColumnU64(0)] = static_cast<uint8_t>(ratings.ColumnInt(1));
  }
  sel.Finalize();
  files.Finalize();
  ratings.Finalize();
  const fs::path active_dir = dir_ / "files";
  const fs::path deleted_dir = dir_ / "deleted" / "files";
  std::error_code ec;
  fs::create_directories(active_dir, ec);
  if (ec) {
    if (log) *log = "cannot create ride files folder: " + ec.message();
    return false;
  }
  struct Moved {
    fs::path from;
    fs::path to;
  };
  std::vector<Moved> moved;
  auto move_back = [&]() {
    for (auto it = moved.rbegin(); it != moved.rend(); ++it) {
      std::error_code back_ec;
      fs::rename(it->to, it->from, back_ec);
    }
  };
  for (uint32_t i = 0; i < r.file_count && i < kMaxFiles; ++i) {
    const char* ext = i == 0 ? ".car" : ".jpg";
    const fs::path from = deleted_dir / (Hex32(r.file_ids[i]) + ext);
    const fs::path to = active_dir / (Hex32(r.file_ids[i]) + ext);
    fs::path source = from;
    if (!fs::exists(source)) {
      if (fs::exists(to)) {
        bool referenced = false;
        for (const auto& active : records_) {
          for (uint32_t j = 0; j < active.file_count && j < kMaxFiles; ++j) {
            if (active.file_ids[j] == r.file_ids[i]) referenced = true;
          }
        }
        if (referenced) {
          move_back();
          if (log) *log = "active ride file already exists";
          return false;
        }
        moved.push_back({from, to});
        continue;
      }
      source = FindOrphanFile(dir_ / "files.orphan", from.filename().string());
    }
    if (source.empty()) {
      move_back();
      if (log) *log = "deleted ride file is missing";
      return false;
    }
    if (fs::exists(to)) {
      move_back();
      if (log) *log = "active ride file already exists";
      return false;
    }
    fs::rename(source, to, ec);
    if (ec) {
      move_back();
      if (log) *log = "cannot restore ride file: " + ec.message();
      return false;
    }
    moved.push_back({source, to});
  }
  if (!db_->Begin(&error)) {
    move_back();
    if (log) *log = "cannot begin restore: " + error;
    return false;
  }
  auto fail = [&](const std::string& why) {
    db_->Rollback();
    move_back();
    if (log) *log = why;
    return false;
  };
  if (!InsertRide(*db_, r, &error) || !InsertRideFiles(*db_, r, &error)) {
    return fail("cannot restore ride: " + error);
  }
  larecomp::online::SqliteStatement rating_ins;
  if (!db_->Prepare(rating_ins,
      "INSERT INTO ratings(record_id, rater, value) VALUES (?, ?, ?);", &error))
    return fail("cannot restore ratings: " + error);
  for (const auto& [rater, value] : archived_ratings) {
    rating_ins.Reset();
    if (!rating_ins.BindInt(1, r.id) || !rating_ins.BindU64(2, rater) ||
        !rating_ins.BindInt(3, value) || !rating_ins.StepDone(&error))
      return fail("cannot restore ratings: " + error);
  }
  larecomp::online::SqliteStatement del_ratings, del_files, del_ride;
  if (!db_->Prepare(del_ratings, "DELETE FROM deleted_ride_ratings WHERE record_id = ?;",
                    &error) ||
      !del_ratings.BindInt(1, id) || !del_ratings.StepDone(&error) ||
      !db_->Prepare(del_files, "DELETE FROM deleted_ride_files WHERE record_id = ?;",
                    &error) ||
      !del_files.BindInt(1, id) || !del_files.StepDone(&error) ||
      !db_->Prepare(del_ride, "DELETE FROM deleted_rides WHERE id = ?;", &error) ||
      !del_ride.BindInt(1, id) || !del_ride.StepDone(&error))
    return fail("cannot clear deleted ride archive: " + error);
#ifdef LARECOMP_SQLITE_TEST
  if (auto hook = TestRmrAdminCommitHook()) hook();
#endif
  if (!db_->Commit(&error)) return fail("cannot commit restore: " + error);
  records_.push_back(r);
  if (!archived_ratings.empty()) ratings_[id] = std::move(archived_ratings);
  Recount(records_.back());
  ride_bytes_ = UsageBytesLocked();
  std::string extra;
  CheckQuotaAlertLocked(&extra);
  if (log) *log = "restored ride " + Hex32(id) + extra;
  return true;
#else
  (void)id;
  if (log) *log = "admin restore needs the SQLite server store";
  return false;
#endif
}

bool Store::AdminClearPin(uint64_t owner, std::string* log) {
  std::lock_guard<std::mutex> lock(mutex_);
#ifdef LARECOMP_RMR_SQLITE
  if (!db_) {
    if (log) *log = "database is not open";
    return false;
  }
  std::string error;
  larecomp::online::SqliteStatement del;
  if (!db_->Prepare(del, "DELETE FROM owner_pins WHERE owner = ?;", &error) ||
      !del.BindText(1, Hex64(owner)) || !del.StepDone(&error)) {
    if (log) *log = error.empty() ? "cannot clear owner pin" : error;
    return false;
  }
  if (sqlite3_changes(db_->handle()) == 0) {
    if (log) *log = "owner pin not found";
    return false;
  }
  pins_.erase(owner);
  if (log) *log = "cleared owner pin " + Hex64(owner);
  return true;
#else
  (void)owner;
  if (log) *log = "admin clear-pin needs the SQLite server store";
  return false;
#endif
}

bool Store::AdminPinKeyHex(uint64_t owner, std::string* key_hex, std::string* log) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (key_hex) key_hex->clear();
#ifdef LARECOMP_RMR_SQLITE
  if (!db_) {
    if (log) *log = "database is not open";
    return false;
  }
  std::string error;
  larecomp::online::SqliteStatement sel;
  bool found = false;
  if (!db_->Prepare(sel, "SELECT token_key FROM owner_pins WHERE owner = ?;", &error) ||
      !sel.BindText(1, Hex64(owner)) || !sel.Step(&found, &error)) {
    if (log) *log = error.empty() ? "cannot read owner pin" : error;
    return false;
  }
  if (!found) {
    if (log) *log = "owner pin not found";
    return false;
  }
  const std::string found_key = sel.ColumnText(0);
  if (found_key.empty()) {
    if (log) *log = "owner pin has no key hex (clear-pin and write again)";
    return false;
  }
  if (key_hex) *key_hex = found_key;
  if (log) *log = "owner pin " + Hex64(owner) + " key " + found_key;
  return true;
#else
  (void)owner;
  if (log) *log = "admin key-hex needs the SQLite server store";
  return false;
#endif
}

// ------------------------------------------------------------ dispatch ----

Response Store::Handle(const Request& req, std::string* log_line,
                       const std::string& address, BanSets bans,
                       int64_t now_unix) {
  std::lock_guard<std::mutex> lock(mutex_);
  ban_sets_ = bans;
  ban_now_unix_ = now_unix;
  // Reads leave the records alone and keep the cached ranking; anything else
  // may change them, so the ranking is rebuilt after it as well as before.
  const bool reads_only = req.op == Op::kTableSize || req.op == Op::kByOwner ||
                          req.op == Op::kRandom || req.op == Op::kByRank ||
                          req.op == Op::kDownload || req.op == Op::kTournament ||
                          req.op == Op::kRewards;
  if (!reads_only) Changed();
  const uint64_t me = OwnerKeyFromToken(req.token);
  Response resp;
  std::string log = std::string(OpName(req.op)) + " by " + Hex64(me).substr(0, 8);

  switch (req.op) {
    case Op::kTableSize: {
      RankedCache scratch;
      resp.count = static_cast<uint32_t>(RankedCached(req.min_ratings, scratch).list.size());
      log += " -> " + std::to_string(resp.count);
      break;
    }

    case Op::kByOwner: {
      const size_t max = std::clamp<size_t>(req.count, 1, kMaxPage);
      for (const auto& r : records_)
        if (r.owner == req.owner && !RideBannedLocked(r) && resp.records.size() < max)
          resp.records.push_back(r);
      FillRanks(resp.records, kDefaultMinRanked);
      log += " owner=" + Hex64(req.owner).substr(0, 8) + " -> " + std::to_string(resp.records.size());
      break;
    }

    case Op::kRandom: {
      std::vector<const Record*> fresh, seen;
      for (const auto& r : records_) {
        if (r.owner == me) continue;
        if (RideBannedLocked(r)) continue;
        if (req.content_mask && r.content < 32 && !((req.content_mask >> r.content) & 1)) continue;
        if (r.num_ratings < req.min_ratings) continue;
        if (req.max_ratings && r.num_ratings > req.max_ratings) continue;
        auto it = ratings_.find(r.id);
        const bool rated = it != ratings_.end() && it->second.count(me);
        (rated ? seen : fresh).push_back(&r);
      }
      std::shuffle(fresh.begin(), fresh.end(), rng_);
      std::shuffle(seen.begin(), seen.end(), rng_);
      const size_t want = std::clamp<size_t>(req.count, 1, kMaxRandomCandidates);
      for (const auto* list : {&fresh, &seen})
        for (const Record* r : *list)
          if (resp.records.size() < want) resp.records.push_back(*r);
      FillRanks(resp.records, kDefaultMinRanked);
      log += " max_ratings=" + std::to_string(req.max_ratings) + " -> " +
             std::to_string(resp.records.size()) + " (" + std::to_string(fresh.size()) +
             " unrated by requester)";
      break;
    }

    case Op::kByRank: {
      RankedCache scratch;
      const auto& ranked = RankedCached(req.min_ratings, scratch).list;
      const size_t start = req.start ? req.start : 1;
      const size_t count = std::clamp<size_t>(req.count, 1, kMaxPage);
      for (size_t i = start - 1; i < ranked.size() && resp.records.size() < count; ++i) {
        Record r = *ranked[i];
        r.rank = static_cast<uint32_t>(i + 1);
        resp.records.push_back(std::move(r));
      }
      log += " from #" + std::to_string(start) + " -> " + std::to_string(resp.records.size()) +
             " of " + std::to_string(ranked.size());
      break;
    }

    case Op::kRate: {
      Record* r = FindById(req.record_id);
      if (!r) r = FindByOwner(req.owner);
      if (!r) {
        resp.err = kFileNotFound;  // soft failure in the game
        log += " " + Hex32(req.record_id) + " -> no such ride";
        break;
      }
      if (RideBannedLocked(*r)) {
        resp.err = kNotAllowed;
        log += " " + Hex32(r->id) + " -> banned ride refused";
        break;
      }
      if (r->owner == me) {
        resp.err = kInvalidArgs;  // soft failure; the game never offers it
        log += " -> own ride refused";
        break;
      }
      PinUpdate pin;
#ifdef LARECOMP_RMR_SQLITE
      const std::array<uint8_t, 32> digest = TokenDigest(req.token);
      const PinCheck check = CheckOwnerPin(me, digest);
      if (check == PinCheck::kMismatch) {
        resp.err = kNotAllowed;
        log += " owner token mismatch (refused)";
        break;
      }
      if (check == PinCheck::kCorrupt) {
        resp.err = kUnknown;
        log += " corrupt owner pin (refused)";
        break;
      }
      if (check == PinCheck::kMissing) {
        pin.needed = true;
        pin.legacy = FindByOwner(me) != nullptr;
        pin.pinned_at = NowSec();
        pin.hash = digest;
        pin.key_hex = TokenKeyHex(req.token);
      }
#endif
      const uint8_t v = static_cast<uint8_t>(std::clamp<int>(req.rating, 1, 10));
      resp = AddressLimitRefusal(address, me, false, false, true, NowSec() / 86400, log);
      if (resp.err != kOk) break;
      const Record old = *r;
      const auto previous = ratings_.find(r->id);
      const bool had_ratings = previous != ratings_.end();
      const Ratings old_ratings = had_ratings ? previous->second : Ratings{};
      ratings_[r->id][me] = v;
      Recount(*r);
      WriteAccounting acct;
      acct.address = address;
      acct.owner = me;
      acct.day = NowSec() / 86400;
      acct.new_ride = false;
      acct.count_write = false;
      acct.count_rating = true;
      if (!SaveRating(*r, me, v, pin, acct)) {
        *r = old;
        if (had_ratings) ratings_[r->id] = old_ratings;
        else ratings_.erase(r->id);
        resp.err = kUnknown;
        log += " (SAVE FAILED";
        if (!save_error_.empty()) log += ": " + save_error_;
        log += ")";
        break;
      }
#ifdef LARECOMP_RMR_SQLITE
      if (pin.needed) {
        PinEntry entry;
        entry.hash = pin.hash;
        entry.key_hex = pin.key_hex;
        entry.legacy = pin.legacy;
        pins_[me] = entry;
        log += pin.legacy ? " legacy owner pinned" : " owner pinned";
      }
#endif
      resp.num_ratings = r->num_ratings;
      resp.average = r->average;
      resp.records.push_back(*r);
      FillRanks(resp.records, kDefaultMinRanked);
      char buf[96];
      std::snprintf(buf, sizeof(buf), " %s = %u -> %.2f over %u", Hex32(r->id).c_str(), v,
                    r->average, r->num_ratings);
      log += buf;
      break;
    }

    case Op::kUpload:
      resp = Upload(req, me, log, address);
      break;

    case Op::kOverwrite: {
      Record* r = FindById(req.record_id);
      if (!r || r->owner != me) r = FindByOwner(me);
      resp = r ? Overwrite(req, me, *r, log, address) : Upload(req, me, log, address);
      break;
    }

    case Op::kUserData: {
      Record* r = FindById(req.record_id);
      if (!r) r = FindByOwner(req.owner);
      if (!r) {
        resp.err = kFileNotFound;
        log += " " + Hex32(req.record_id) + " -> no such ride";
        break;
      }
      if (RideBannedLocked(*r)) {
        resp.err = kNotAllowed;
        log += " " + Hex32(r->id) + " -> banned ride refused";
        break;
      }
      const Record old = *r;
      const bool owner_update = r->owner == me;
      PinUpdate pin;
#ifdef LARECOMP_RMR_SQLITE
      const std::array<uint8_t, 32> digest = TokenDigest(req.token);
      const PinCheck check = CheckOwnerPin(me, digest);
      if (check == PinCheck::kMismatch) {
        resp.err = kNotAllowed;
        log += " owner token mismatch (refused)";
        break;
      }
      if (check == PinCheck::kCorrupt) {
        resp.err = kUnknown;
        log += " corrupt owner pin (refused)";
        break;
      }
      if (check == PinCheck::kMissing && owner_update) {
        pin.needed = true;
        pin.legacy = true;
        pin.pinned_at = NowSec();
        pin.hash = digest;
        pin.key_hex = TokenKeyHex(req.token);
      }
#endif
      resp = AddressLimitRefusal(address, me, false, owner_update, !owner_update,
                                 NowSec() / 86400, log);
      if (resp.err != kOk) break;
      if (owner_update) {
        if (req.userdata.size() > kUserDataMax) {
          resp.err = kInvalidArgs;
          break;
        }
        r->userdata = req.userdata;
        log += " owner update " + Hex32(r->id);
      } else {
        // Purchase. Count it here instead of trusting the buyer's copy of the
        // counters, so two buyers at once both count.
        if (r->userdata.size() < kUdUsedBytes || !LoadBe32(&r->userdata[kUdForSale])) {
          resp.err = kNotAllowed;
          log += " purchase of " + Hex32(r->id) + " refused: not for sale";
          break;
        }
        StoreBe32(&r->userdata[kUdPurchases], LoadBe32(&r->userdata[kUdPurchases]) + 1);
        StoreBe32(&r->userdata[kUdPendingReward], LoadBe32(&r->userdata[kUdPendingReward]) + 1);
        log += " purchase of " + Hex32(r->id) + " (sold " +
               std::to_string(LoadBe32(&r->userdata[kUdPurchases])) + "x)";
      }
      r->updated = NowSec();
      WriteAccounting acct;
      acct.address = address;
      acct.owner = me;
      acct.day = NowSec() / 86400;
      acct.new_ride = false;
      acct.count_write = owner_update;
      acct.count_rating = !owner_update;
      if (!SaveUserData(*r, pin, acct)) {
        *r = old;
        resp.err = kUnknown;
        log += " (SAVE FAILED";
        if (!save_error_.empty()) log += ": " + save_error_;
        log += ")";
        break;
      }
#ifdef LARECOMP_RMR_SQLITE
      if (pin.needed) {
        PinEntry entry;
        entry.hash = pin.hash;
        entry.key_hex = pin.key_hex;
        entry.legacy = pin.legacy;
        pins_[me] = entry;
        log += " legacy owner pinned";
      }
#endif
      CheckQuotaAlertLocked(&log);
      resp.records.push_back(*r);
      FillRanks(resp.records, kDefaultMinRanked);
      break;
    }

    case Op::kDownload:
      if (!IsRmrId(req.file_id) || !ReadFile(req.file_id, resp.data)) {
        resp.err = kFileNotFound;
        log += " " + Hex32(req.file_id) + " -> not found";
      } else if (req.max_bytes && resp.data.size() > req.max_bytes) {
        resp.err = kBufferOverflow;
        resp.data.clear();
        log += " " + Hex32(req.file_id) + " -> larger than the game buffer";
      } else {
        log += " " + Hex32(req.file_id) + " -> " + std::to_string(resp.data.size()) + " bytes";
      }
      break;

    case Op::kTournament: {
      const tournament::Definition d =
          tournament::Current(static_cast<int64_t>(std::time(nullptr)), dir_);
      resp.data = tournament::EncodeGuest(d);
      resp.count = d.week;
      awards_.NoteServed(d);
      log += " week " + std::to_string(d.week) + " -> '" + d.name + "' slot " +
             std::to_string(d.table_id);
      break;
    }

    case Op::kRewards: {
      const uint32_t mask = awards_.RewardsFor(me, static_cast<int64_t>(std::time(nullptr)), &log);
      if (mask) {
        resp.data = tournament::EncodeRewardsFile(mask);
        resp.count = mask;
      }
      log += " -> mask " + std::to_string(mask);
      break;
    }
  }

  if (resp.err != kOk) log += " [err " + std::to_string(resp.err) + "]";
  if (log_line) *log_line = log;
  if (!reads_only) Changed();
  ban_sets_ = {};
  ban_now_unix_ = 0;
  return resp;
}

std::vector<uint8_t> Store::HandleWire(const std::vector<uint8_t>& body, std::string* log_line,
                                       const std::string& address, BanSets bans,
                                       int64_t now_unix) {
  Request req;
  Response resp;
  if (!DecodeRequest(body, req)) {
    resp.err = kInvalidArgs;
    if (log_line) *log_line = "malformed request (" + std::to_string(body.size()) + " bytes)";
  } else {
    resp = Handle(req, log_line, address, bans, now_unix);
  }
  return EncodeResponse(resp);
}

}  // namespace rmr
