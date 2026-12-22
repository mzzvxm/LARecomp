#include "lb_store.h"
#include "../durable_file.h"
#ifdef LARECOMP_RMR_SQLITE
#include "../sqlite_store.h"
#ifdef LARECOMP_SQLITE_TEST
#include <thread>
#endif
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <set>

namespace lb {

namespace fs = std::filesystem;

namespace {

constexpr uint32_t kDbMagic = 0x4244424C;  // "LBDB"
constexpr uint32_t kDbVersion = 1;
constexpr uint32_t kMaxViewId = 0xFFFF;    // the title's views are 1..500

int64_t Now() {
  return std::chrono::duration_cast<std::chrono::seconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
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

std::string Hex64(uint64_t v) {
  char buf[17];
  std::snprintf(buf, sizeof(buf), "%016llX", static_cast<unsigned long long>(v));
  return buf;
}

// The key a per-owner daily counter takes in the address_daily table.
std::string OwnerDailyKey(uint64_t owner) { return "o:" + Hex64(owner); }

// Columns the service owns; a client never writes them.
bool ServiceColumn(uint16_t attr) { return attr == kAttrRank || attr == kAttrGamerName; }

bool KnownAgg(uint8_t agg) {
  return agg == kAggLast || agg == kAggSum || agg == kAggMin || agg == kAggMax;
}

#ifdef LARECOMP_RMR_SQLITE
bool SetMetaInt(larecomp::online::SqliteDb& db, const char* key, int64_t value, std::string* error) {
  larecomp::online::SqliteStatement s;
  if (!db.Prepare(s, "INSERT INTO meta(key, value) VALUES (?, ?)"
                     " ON CONFLICT(key) DO UPDATE SET value = excluded.value;", error) ||
      !s.BindText(1, key) || !s.BindInt(2, value) || !s.StepDone(error)) {
    if (error && error->empty()) *error = db.LastError();
    return false;
  }
  return true;
}

bool SetMetaText(larecomp::online::SqliteDb& db, const std::string& key,
                 const std::string& value, std::string* error) {
  larecomp::online::SqliteStatement s;
  if (!db.Prepare(s, "INSERT INTO meta(key, value) VALUES (?, ?)"
                     " ON CONFLICT(key) DO UPDATE SET value = excluded.value;", error) ||
      !s.BindText(1, key) || !s.BindText(2, value) || !s.StepDone(error)) {
    if (error && error->empty()) *error = db.LastError();
    return false;
  }
  return true;
}

bool GetMetaText(larecomp::online::SqliteDb& db, const std::string& key, std::string* out) {
  larecomp::online::SqliteStatement s;
  bool ok = false;
  std::string detail;
  if (!db.Prepare(s, "SELECT value FROM meta WHERE key = ?;", &detail) ||
      !s.BindText(1, key) || !s.Step(&ok, &detail) || !ok || s.IsNull(0)) return false;
  *out = s.ColumnText(0);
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

constexpr const char* kLbSqliteSchema =
    "CREATE TABLE IF NOT EXISTS meta (key TEXT PRIMARY KEY, value INTEGER NOT NULL);"
    "CREATE TABLE IF NOT EXISTS view_rows ("
    " view_id INTEGER NOT NULL, owner BLOB NOT NULL, gamertag TEXT NOT NULL,"
    " updated INTEGER NOT NULL, reached INTEGER NOT NULL, PRIMARY KEY(view_id, owner));"
    "CREATE TABLE IF NOT EXISTS view_cells ("
    " view_id INTEGER NOT NULL, owner BLOB NOT NULL, attr INTEGER NOT NULL,"
    " type INTEGER NOT NULL, bits INTEGER NOT NULL, PRIMARY KEY(view_id, owner, attr));"
    "CREATE TABLE IF NOT EXISTS deleted_view_rows ("
    " view_id INTEGER NOT NULL, owner BLOB NOT NULL, gamertag TEXT NOT NULL,"
    " updated INTEGER NOT NULL, reached INTEGER NOT NULL, PRIMARY KEY(view_id, owner));"
    "CREATE TABLE IF NOT EXISTS deleted_view_cells ("
    " view_id INTEGER NOT NULL, owner BLOB NOT NULL, attr INTEGER NOT NULL,"
    " type INTEGER NOT NULL, bits INTEGER NOT NULL, PRIMARY KEY(view_id, owner, attr));"
    "CREATE TABLE IF NOT EXISTS address_daily ("
    " address TEXT NOT NULL, day INTEGER NOT NULL, new_rows INTEGER NOT NULL,"
    " PRIMARY KEY(address, day));"
    "INSERT OR IGNORE INTO meta(key, value) VALUES ('schema_version', 1);";

constexpr const char* kLbDeletedSchema =
    "CREATE TABLE IF NOT EXISTS deleted_view_rows ("
    " view_id INTEGER NOT NULL, owner BLOB NOT NULL, gamertag TEXT NOT NULL,"
    " updated INTEGER NOT NULL, reached INTEGER NOT NULL, PRIMARY KEY(view_id, owner));"
    "CREATE TABLE IF NOT EXISTS deleted_view_cells ("
    " view_id INTEGER NOT NULL, owner BLOB NOT NULL, attr INTEGER NOT NULL,"
    " type INTEGER NOT NULL, bits INTEGER NOT NULL, PRIMARY KEY(view_id, owner, attr));"
    "CREATE TABLE IF NOT EXISTS address_daily ("
    " address TEXT NOT NULL, day INTEGER NOT NULL, new_rows INTEGER NOT NULL,"
    " PRIMARY KEY(address, day));";
#endif

}  // namespace

Store::Store(fs::path dir) : dir_(std::move(dir)) {}

Store::~Store() {
#ifdef LARECOMP_RMR_SQLITE
  delete db_;
  db_ = nullptr;
#endif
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

uint64_t Store::RowBytes(const Entry& e) const {
  return 24 + e.gamertag.size() + e.cells.size() * 11;
}

uint64_t Store::FullBytesLocked() const {
  uint64_t total = 0;
  for (const auto& [view_id, view] : views_) {
    (void)view_id;
    for (const auto& [owner, e] : view) {
      (void)owner;
      total += RowBytes(e);
    }
  }
  return total;
}

uint64_t Store::TotalBytesLocked() const { return total_bytes_; }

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

Response Store::AddressLimitRefusalLocked(const std::string& address, uint64_t owner,
                                          int64_t day, std::string& log) {
  Response resp;
  if (address.empty()) return resp;
#ifdef LARECOMP_RMR_SQLITE
  if (!db_) return resp;
  PruneAddressDailyLocked(day);
  // The address row and the owner row share the address_daily table: an owner
  // row is keyed "o:<owner hex>", which no address can spell.
  auto rows_today = [&](const std::string& key) {
    larecomp::online::SqliteStatement s;
    std::string detail;
    bool found = false;
    int64_t rows = 0;
    if (db_->Prepare(s,
        "SELECT new_rows FROM address_daily WHERE address = ? AND day = ?;", &detail) &&
        s.BindText(1, key) && s.BindInt(2, day) && s.Step(&found, &detail) && found) {
      rows = s.ColumnInt(0);
    }
    return rows;
  };
  if (limits_.new_rows_per_address_day &&
      rows_today(address) + 1 > limits_.new_rows_per_address_day) {
    resp.err = kNotAllowed;
    log += " daily new-row limit for address (refused)";
    return resp;
  }
  if (limits_.new_rows_per_owner_day &&
      rows_today(OwnerDailyKey(owner)) + 1 > limits_.new_rows_per_owner_day) {
    resp.err = kNotAllowed;
    log += " daily new-row limit for owner (refused)";
    return resp;
  }
#else
  (void)owner;
  (void)day;
#endif
  return resp;
}

Store::Usage Store::usage() {
  std::lock_guard<std::mutex> lock(mutex_);
  Usage u;
  u.views = views_.size();
  u.rows = 0;
  for (const auto& [view_id, view] : views_) {
    (void)view_id;
    u.rows += view.size();
  }
  u.bytes = TotalBytesLocked();
  u.max_views = limits_.max_views;
  u.max_rows = limits_.max_rows;
  u.max_bytes = limits_.max_bytes;
  u.quota_alert_percent = limits_.quota_alert_percent;
  const uint64_t percent = limits_.quota_alert_percent;
  const bool views_alert = limits_.max_views && u.views * 100 >= limits_.max_views * percent;
  const bool rows_alert = limits_.max_rows && u.rows * 100 >= limits_.max_rows * percent;
  const bool bytes_alert = limits_.max_bytes && u.bytes * 100 >= limits_.max_bytes * percent;
  u.quota_alert = views_alert || rows_alert || bytes_alert;
  return u;
}

void Store::CheckQuotaAlertLocked(std::string* log) {
  const uint64_t percent = limits_.quota_alert_percent;
  uint64_t rows = 0;
  for (const auto& [view_id, view] : views_) {
    (void)view_id;
    rows += view.size();
  }
  const uint64_t bytes = TotalBytesLocked();
  const bool over = (limits_.max_views && views_.size() * 100 >= limits_.max_views * percent) ||
                    (limits_.max_rows && rows * 100 >= limits_.max_rows * percent) ||
                    (limits_.max_bytes && bytes * 100 >= limits_.max_bytes * percent);
  if (over && !quota_alert_latched_) {
    quota_alert_latched_ = true;
    if (log) *log += " quota alert";
    std::fprintf(stderr, "leaderboards: quota alert (%zu views, %llu rows, %llu bytes)\n",
                 views_.size(), static_cast<unsigned long long>(rows),
                 static_cast<unsigned long long>(bytes));
  } else if (!over) {
    quota_alert_latched_ = false;
  }
}

void Store::AttachOwnerTokenCheck(OwnerTokenCheck check) {
  std::lock_guard<std::mutex> lock(mutex_);
  owner_token_check_ = std::move(check);
}

void Store::AttachOwnerTokenPin(OwnerTokenPin pin) {
  std::lock_guard<std::mutex> lock(mutex_);
  owner_token_pin_ = std::move(pin);
}

bool Store::Open(std::string* error) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::error_code ec;
  fs::create_directories(dir_, ec);
  if (ec) {
    if (error) *error = "cannot create " + dir_.string() + ": " + ec.message();
    return false;
  }
#ifdef LARECOMP_RMR_SQLITE
  if (!OpenSqlite(error)) return false;
#else
  if (!Load(error)) return false;
#endif
  total_bytes_ = FullBytesLocked();
  TouchAll();
  if (const size_t bad = UnrankableRowsLocked()) {
    std::fprintf(stderr,
                 "leaderboards: %zu row(s) hold a rating that cannot be ranked (not a finite number);"
                 " they stay in the database and are left out of the rankings\n", bad);
  }
  return true;
}

std::vector<uint64_t> Store::Ranked(const View& view) const {
  // A row whose rating cell cannot be ranked (not a finite
  // number) stays in the view and in the database but is left out of the order.
  struct Key {
    uint64_t owner;
    uint8_t type;
    int64_t bits;
    int64_t reached;
  };
  std::vector<Key> keys;
  keys.reserve(view.size());
  for (const auto& [owner, e] : view) {
    auto it = e.cells.find(kAttrRating);
    if (it == e.cells.end()) continue;
    if (!IsRankableCell(kAttrRating, it->second.type, it->second.bits)) continue;
    keys.push_back(Key{owner, it->second.type, it->second.bits, e.reached});
  }
  // Rows of one type compare by value; a view mixing types orders by type
  // first, so the comparison stays a strict weak order.
  std::sort(keys.begin(), keys.end(), [](const Key& a, const Key& b) {
    if (a.type != b.type) return a.type > b.type;
    const int c = CompareValues(a.type, a.bits, b.bits);
    if (c != 0) return c > 0;
    if (a.reached != b.reached) return a.reached < b.reached;
    return a.owner < b.owner;
  });
  std::vector<uint64_t> owners;
  owners.reserve(keys.size());
  for (const Key& k : keys) owners.push_back(k.owner);
  return owners;
}

const Store::RankCache& Store::RankedCached(uint32_t view_id, const View& view) {
  auto it = rank_cache_.find(view_id);
  if (it != rank_cache_.end()) return it->second;
  ++rank_builds_;
  RankCache cache;
  cache.order = Ranked(view);
  cache.position.reserve(cache.order.size());
  for (size_t i = 0; i < cache.order.size(); ++i) cache.position.emplace(cache.order[i], i);
  return rank_cache_.emplace(view_id, std::move(cache)).first->second;
}

void Store::Touch(uint32_t view_id) {
  rank_cache_.erase(view_id);
  summary_valid_ = false;
}

void Store::TouchAll() {
  rank_cache_.clear();
  summary_valid_ = false;
}

size_t Store::UnrankableRowsLocked() const {
  size_t n = 0;
  for (const auto& [id, view] : views_) {
    (void)id;
    for (const auto& [owner, e] : view) {
      (void)owner;
      auto it = e.cells.find(kAttrRating);
      if (it != e.cells.end() && !IsRankableCell(kAttrRating, it->second.type, it->second.bits)) ++n;
    }
  }
  return n;
}

Row Store::MakeRow(uint64_t owner, const Entry& e, uint32_t rank) const {
  Row r;
  r.owner = owner;
  r.gamertag = e.gamertag;
  r.rank = rank;
  r.updated = e.updated;
  if (auto it = e.cells.find(kAttrRating); it != e.cells.end()) r.rating = it->second.bits;
  for (const auto& [attr, cell] : e.cells) {
    if (!IsValidColumn(attr, cell.type, cell.bits)) continue;
    Value v;
    v.attr = attr;
    v.type = cell.type;
    v.bits = cell.bits;
    r.columns.push_back(v);
  }
  return r;
}

Response Store::PrepareWriteLocked(const Request& req, uint64_t owner,
                                   const std::string& address, std::string& log,
                                   Entry* out_entry, bool* had_entry_out, bool* had_view_out,
                                   int64_t* day_out, uint64_t* new_bytes_out, int64_t now) {
  Response resp;
  if (req.view == 0 || req.view > kMaxViewId || req.columns.empty()) {
    resp.err = kInvalidArgs;
    log += " rejected (view/columns)";
    return resp;
  }
  // Validate the entire request before creating or changing a row.
  std::set<uint16_t> attributes;
  auto view = views_.find(req.view);
  if (view != views_.end()) {
    auto entry = view->second.find(owner);
    if (entry != view->second.end())
      for (const auto& [attr, cell] : entry->second.cells) attributes.insert(attr);
  }
  for (const Value& v : req.columns)
    if (!ServiceColumn(v.attr) && KnownAgg(v.agg)) attributes.insert(v.attr);
  if (attributes.size() > kMaxColumns) {
    resp.err = kInvalidArgs;
    log += " rejected (too many columns)";
    return resp;
  }
  const int64_t day = now / 86400;
  const bool had_view = view != views_.end();
  const bool had_entry = had_view && view->second.count(owner);
  if (!had_entry) {
    resp = AddressLimitRefusalLocked(address, owner, day, log);
    if (resp.err != kOk) return resp;
  }
  Entry old;
  if (had_entry) old = view->second.at(owner);
  Entry e = old;
  const std::string tag = rmr::SanitizeGamertag(req.gamertag);
  if (!tag.empty()) e.gamertag = tag;
  bool rating_moved = false;
  for (const Value& v : req.columns) {
    if (ServiceColumn(v.attr)) continue;
    if (!KnownAgg(v.agg)) continue;
    auto it = e.cells.find(v.attr);
    // A stored NaN or infinity is replaced by the incoming value, not summed into.
    const bool have = it != e.cells.end() && it->second.type == v.type &&
                      !IsNonFinite(it->second.type, it->second.bits);
    const int64_t before = have ? it->second.bits : 0;
    const int64_t after = Aggregate(v.type, v.agg, have, before, v.bits);
    if (!IsValidColumn(v.attr, v.type, after)) {
      resp.err = kInvalidArgs;
      log += " rejected (value out of range)";
      return resp;
    }
    e.cells[v.attr] = Cell{v.type, after};
    if (v.attr == kAttrRating && (!have || after != before)) rating_moved = true;
    char buf[64];
    std::snprintf(buf, sizeof(buf), " %u=%lld", v.attr, static_cast<long long>(after));
    log += buf;
  }
  e.updated = now;
  if (rating_moved || e.reached == 0) e.reached = now;
  uint64_t rows = 0;
  for (const auto& [view_id, view_rows] : views_) {
    (void)view_id;
    rows += view_rows.size();
  }
  const uint64_t old_bytes = had_entry ? RowBytes(old) : 0;
  const uint64_t new_row_bytes = RowBytes(e);
  const uint64_t new_bytes = TotalBytesLocked() - old_bytes + new_row_bytes;
  if (!had_view && limits_.max_views && views_.size() + 1 > limits_.max_views) {
    resp.err = kNotAllowed;
    log += " rejected (view quota)";
    return resp;
  }
  if (!had_entry && limits_.max_rows && rows + 1 > limits_.max_rows) {
    resp.err = kNotAllowed;
    log += " rejected (row quota)";
    return resp;
  }
  if (limits_.max_bytes && new_row_bytes > old_bytes && new_bytes > limits_.max_bytes) {
    resp.err = kNotAllowed;
    log += " rejected (byte quota)";
    return resp;
  }
  if (out_entry) *out_entry = std::move(e);
  if (had_entry_out) *had_entry_out = had_entry;
  if (had_view_out) *had_view_out = had_view;
  if (day_out) *day_out = day;
  if (new_bytes_out) *new_bytes_out = new_bytes;
  return resp;
}

Response Store::Write(const Request& req, uint64_t owner, std::string& log,
                      const std::string& address, bool* had_entry_out) {
  Response resp;
  Entry e;
  bool had_entry = false;
  bool had_view = false;
  int64_t day = 0;
  uint64_t new_bytes = 0;
  resp = PrepareWriteLocked(req, owner, address, log, &e, &had_entry, &had_view, &day,
                            &new_bytes, NowSec());
  if (had_entry_out) *had_entry_out = had_entry;
  if (resp.err != kOk) return resp;
  Entry old;
  if (had_entry) old = views_[req.view].at(owner);
  views_[req.view][owner] = e;
  Touch(req.view);
  bool saved = false;
  save_error_.clear();
#ifdef LARECOMP_RMR_SQLITE
  saved = SaveWriteSqlite(req.view, owner, e, address, day, !had_entry, &save_error_);
#else
  saved = Save();
  if (!saved) save_error_ = "cannot write leaderboards.db";
#endif
  if (!saved) {
    if (had_entry) views_[req.view][owner] = std::move(old);
    else {
      views_[req.view].erase(owner);
      if (!had_view) views_.erase(req.view);
    }
    Touch(req.view);
    resp.err = kUnknown;
    log += " (SAVE FAILED";
    if (!save_error_.empty()) log += ": " + save_error_;
    log += ")";
  } else {
    total_bytes_ = new_bytes;
    CheckQuotaAlertLocked(&log);
  }
  return resp;
}

Response Store::Handle(const Request& req, std::string* log_line,
                       const std::string& address) {
  const uint64_t requester = rmr::OwnerKeyFromToken(req.token);
  std::string log = std::string(OpName(req.op)) + " view " + std::to_string(req.view) + " by " +
                    Hex64(requester);
  Response resp;
  if (req.op == Op::kWrite) {
    OwnerTokenCheck check;
    OwnerTokenPin pin;
    bool had_entry = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      std::string probe_log;
      Entry ignored;
      bool probe_had_entry = false;
      bool probe_had_view = false;
      int64_t probe_day = 0;
      uint64_t probe_new_bytes = 0;
      Response pre = PrepareWriteLocked(req, requester, address, probe_log, &ignored,
                                        &probe_had_entry, &probe_had_view, &probe_day,
                                        &probe_new_bytes, NowSec());
      if (pre.err != kOk) {
        log += probe_log;
        if (log_line) *log_line = std::move(log);
        return pre;
      }
      had_entry = probe_had_entry;
      check = owner_token_check_;
      pin = owner_token_pin_;
    }
    // Both hooks run before/after the leaderboard mutex, never under it: the
    // check is read-only and may take the ride store's mutex; the pin commits
    // only after a saved row.
    if (check && !check(requester, req.token, had_entry, &log)) {
      resp.err = kNotAllowed;
      if (log_line) *log_line = std::move(log);
      return resp;
    }
    bool wrote_had_entry = had_entry;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      resp = Write(req, requester, log, address, &wrote_had_entry);
    }
    if (resp.err == kOk && pin &&
        !pin(requester, req.token, wrote_had_entry, &log)) {
      resp.err = kNotAllowed;
    }
    if (log_line) *log_line = std::move(log);
    return resp;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  auto vit = views_.find(req.view);
  static const RankCache kNoRanks;
  const RankCache& ranks = vit == views_.end() ? kNoRanks : RankedCached(req.view, vit->second);
  const std::vector<uint64_t>& order = ranks.order;
  resp.total = static_cast<uint32_t>(order.size());
  const uint32_t count = std::min<uint32_t>(req.count, kMaxRows);
  auto emit = [&](size_t index) {
    const uint64_t owner = order[index];
    resp.rows.push_back(MakeRow(owner, vit->second.at(owner), static_cast<uint32_t>(index + 1)));
  };
  switch (req.op) {
    case Op::kSize:
      break;
    case Op::kByRank: {
      const size_t first = req.start > 0 ? req.start - 1 : 0;
      for (size_t i = first; i < order.size() && resp.rows.size() < count; ++i) emit(i);
      break;
    }
    case Op::kByPivot: {
      auto it = ranks.position.find(req.pivot);
      if (it == ranks.position.end() || count == 0) break;
      const size_t at = it->second;
      size_t first = at > count / 2 ? at - count / 2 : 0;
      if (first + count > order.size()) first = order.size() > count ? order.size() - count : 0;
      for (size_t i = first; i < order.size() && resp.rows.size() < count; ++i) emit(i);
      break;
    }
    case Op::kByOwners: {
      for (uint64_t owner : req.owners) {
        auto it = ranks.position.find(owner);
        if (it != ranks.position.end()) emit(it->second);
      }
      break;
    }
    default:
      resp.err = kInvalidArgs;
      break;
  }
  log += " -> " + std::to_string(resp.rows.size()) + " of " + std::to_string(resp.total);
  if (log_line) *log_line = std::move(log);
  return resp;
}

std::vector<uint8_t> Store::HandleWire(const std::vector<uint8_t>& body, std::string* log_line,
                                       const std::string& address) {
  Request req;
  if (!DecodeRequest(body, req)) {
    if (log_line) *log_line = "undecodable request (" + std::to_string(body.size()) + " bytes)";
    Response resp;
    resp.err = kInvalidArgs;
    return EncodeResponse(resp);
  }
  return EncodeResponse(Handle(req, log_line, address));
}

std::string Store::Summary() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (summary_valid_) return summary_cache_;
  ++summary_builds_;
  size_t rows = 0;
  std::map<uint64_t, bool> players;
  for (const auto& [id, view] : views_) {
    rows += view.size();
    for (const auto& [owner, e] : view) players[owner] = true;
  }
  summary_cache_ = std::to_string(views_.size()) + " leaderboard(s), " + std::to_string(rows) +
                   " row(s), " + std::to_string(players.size()) + " player(s)";
  summary_valid_ = true;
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

std::vector<uint64_t> Store::TopWrittenBetween(uint32_t view, size_t n, int64_t from, int64_t to) {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<uint64_t> out;
  auto vit = views_.find(view);
  if (vit == views_.end()) return out;
  for (uint64_t owner : RankedCached(view, vit->second).order) {
    if (out.size() >= n) break;
    const Entry& e = vit->second.at(owner);
    if (e.updated >= from && e.updated < to) out.push_back(owner);
  }
  return out;
}

size_t Store::DropWrittenBefore(uint32_t view, int64_t before) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto vit = views_.find(view);
  if (vit == views_.end()) return 0;
  View old = vit->second;
  size_t dropped = 0;
  uint64_t removed_bytes = 0;
  for (auto it = vit->second.begin(); it != vit->second.end();) {
    if (it->second.updated < before) {
      removed_bytes += RowBytes(it->second);
      it = vit->second.erase(it);
      ++dropped;
    } else {
      ++it;
    }
  }
  if (vit->second.empty()) views_.erase(vit);
  Touch(view);
  bool saved = true;
  std::string sqlite_error;
  if (dropped) {
#ifdef LARECOMP_RMR_SQLITE
    saved = DropSqliteBefore(view, before, &dropped, &sqlite_error);
#else
    saved = Save();
#endif
  }
  if (!saved) {
    views_[view] = std::move(old);
    Touch(view);
    std::fprintf(stderr, "leaderboards: cannot save dropped rows%s\n",
                 sqlite_error.empty() ? "" : (": " + sqlite_error).c_str());
    return 0;
  }
  total_bytes_ = total_bytes_ >= removed_bytes ? total_bytes_ - removed_bytes
                                               : FullBytesLocked();
  return dropped;
}

bool Store::AdminDeleteRow(uint32_t view, uint64_t owner, std::string* log) {
  std::lock_guard<std::mutex> lock(mutex_);
#ifdef LARECOMP_RMR_SQLITE
  auto vit = views_.find(view);
  if (vit == views_.end() || !vit->second.count(owner)) {
    if (log) *log = "leaderboard row not found";
    return false;
  }
  const uint64_t removed_bytes = RowBytes(vit->second.at(owner));
  std::string error;
  if (!DeleteRowSqlite(view, owner, &error)) {
    if (log) *log = error;
    return false;
  }
  vit->second.erase(owner);
  if (vit->second.empty()) views_.erase(vit);
  Touch(view);
  total_bytes_ = total_bytes_ >= removed_bytes ? total_bytes_ - removed_bytes
                                               : FullBytesLocked();
  std::string extra;
  CheckQuotaAlertLocked(&extra);
  if (log) *log = "deleted leaderboard row " + Hex64(owner) + " from view " +
                  std::to_string(view) + extra;
  return true;
#else
  (void)view;
  (void)owner;
  if (log) *log = "admin delete needs the SQLite server store";
  return false;
#endif
}

bool Store::AdminRestoreRow(uint32_t view, uint64_t owner, std::string* log) {
  std::lock_guard<std::mutex> lock(mutex_);
#ifdef LARECOMP_RMR_SQLITE
  auto vit = views_.find(view);
  if (vit != views_.end() && vit->second.count(owner)) {
    if (log) *log = "leaderboard row is already active";
    return false;
  }
  Entry e;
  std::string error;
  if (!ReadDeletedRowSqlite(view, owner, &e, &error)) {
    if (log) *log = error;
    return false;
  }
  uint64_t rows = 0;
  for (const auto& [view_id, view_rows] : views_) {
    (void)view_id;
    rows += view_rows.size();
  }
  const uint64_t row_bytes = RowBytes(e);
  const uint64_t bytes = TotalBytesLocked();
  if (vit == views_.end() && limits_.max_views && views_.size() + 1 > limits_.max_views) {
    if (log) *log = "restore refused by leaderboard view quota";
    return false;
  }
  if (limits_.max_rows && rows + 1 > limits_.max_rows) {
    if (log) *log = "restore refused by leaderboard row quota";
    return false;
  }
  if (limits_.max_bytes && bytes + row_bytes > limits_.max_bytes) {
    if (log) *log = "restore refused by leaderboard byte quota";
    return false;
  }
  if (!RestoreRowSqlite(view, owner, e, &error)) {
    if (log) *log = error;
    return false;
  }
  views_[view][owner] = std::move(e);
  Touch(view);
  total_bytes_ += row_bytes;
  std::string extra;
  CheckQuotaAlertLocked(&extra);
  if (log) *log = "restored leaderboard row " + Hex64(owner) + " in view " +
                  std::to_string(view) + extra;
  return true;
#else
  (void)view;
  (void)owner;
  if (log) *log = "admin restore needs the SQLite server store";
  return false;
#endif
}

bool Store::SaveNow() {
  std::lock_guard<std::mutex> lock(mutex_);
#ifdef LARECOMP_RMR_SQLITE
  if (!db_) return false;
  std::string error, warning;
  if (!db_->Flush(&error, &warning)) {
    std::fprintf(stderr, "leaderboards: cannot flush SQLite database: %s\n", error.c_str());
    return false;
  }
  if (!warning.empty())
    std::fprintf(stderr, "leaderboards: SQLite checkpoint skipped at shutdown: %s\n", warning.c_str());
  return true;
#else
  return Save();
#endif
}

bool Store::Save() {
  rmr::Writer w;
  w.U32(kDbMagic);
  w.U32(kDbVersion);
  w.U32(static_cast<uint32_t>(views_.size()));
  for (const auto& [id, view] : views_) {
    w.U32(id);
    w.U32(static_cast<uint32_t>(view.size()));
    for (const auto& [owner, e] : view) {
      w.U64(owner);
      w.Str(e.gamertag);
      w.I64(e.updated);
      w.I64(e.reached);
      w.U32(static_cast<uint32_t>(e.cells.size()));
      for (const auto& [attr, cell] : e.cells) {
        w.U32(attr);
        w.U8(cell.type);
        w.I64(cell.bits);
      }
    }
  }
  return larecomp::online::DurableWrite(dir_ / "leaderboards.db", w.buffer());
}

bool Store::ParseLegacyBytes(const std::vector<uint8_t>& bytes,
                             std::map<uint32_t, View>& out, bool* trimmed_out) const {
  out.clear();
  bool trimmed = false;
  rmr::Reader rd(bytes.data(), bytes.size());
  uint32_t magic, version, nviews;
  bool ok = rd.U32(magic) && magic == kDbMagic && rd.U32(version) && version == kDbVersion &&
            rd.U32(nviews);
  for (uint32_t v = 0; ok && v < nviews; ++v) {
    uint32_t id = 0, nrows = 0;
    ok = rd.U32(id) && rd.U32(nrows);
    if (!ok) break;
    if (nrows == 0) continue;
    View& view = out[id];
    for (uint32_t r = 0; ok && r < nrows; ++r) {
      uint64_t owner;
      Entry e;
      uint32_t ncells;
      ok = rd.U64(owner) && rd.Str(e.gamertag, rmr::kGamertagMax) && rd.I64(e.updated) &&
           rd.I64(e.reached) && rd.U32(ncells);
      if (ok && ncells > kMaxColumns) trimmed = true;
      std::vector<uint16_t> kept;
      for (uint32_t c = 0; ok && c < ncells; ++c) {
        uint32_t attr;
        Cell cell;
        ok = rd.U32(attr) && attr <= 0xFFFF && rd.U8(cell.type) && rd.I64(cell.bits);
        if (!ok) break;
        const auto key = static_cast<uint16_t>(attr);
        if (e.cells.count(key)) {
          e.cells[key] = cell;
        } else if (e.cells.size() < kMaxColumns) {
          e.cells[key] = cell;
          kept.push_back(key);
        } else if (key == kAttrRating) {
          e.cells.erase(kept.back());
          kept.pop_back();
          e.cells[key] = cell;
          trimmed = true;
        } else {
          trimmed = true;
        }
      }
      if (ok) view[owner] = std::move(e);
    }
  }
  if (!ok || !rd.AtEnd()) {
    out.clear();
    return false;
  }
  if (trimmed_out) *trimmed_out = trimmed;
  return true;
}

bool Store::Load(std::string* error) {
  views_.clear();
  TouchAll();
  const fs::path path = dir_ / "leaderboards.db";
  const fs::path backup = dir_ / "leaderboards.db.bak";
  std::error_code ec;
  const bool exists = fs::exists(path, ec);
  if (ec) { if (error) *error = "cannot inspect " + path.string(); return false; }
  const bool backup_exists = fs::exists(backup, ec);
  if (ec) { if (error) *error = "cannot inspect " + backup.string(); return false; }
  if (!exists && !backup_exists) return true;
  std::vector<uint8_t> bytes;
  bool trimmed = false;
  auto parse = [&](const fs::path& file) {
    views_.clear(); TouchAll(); bytes.clear(); trimmed = false;
    if (!ReadAll(file, bytes)) return false;
    return ParseLegacyBytes(bytes, views_, &trimmed);
  };
  if (!(exists && parse(path))) {
    if (!backup_exists || !parse(backup)) {
      if (error) *error = "cannot load " + path.string() + " or " + backup.string();
      return false;
    }
    if (!larecomp::online::DurableWrite(path, bytes, false, false)) {
      if (error) *error = "cannot restore " + path.string() + " from " + backup.string();
      return false;
    }
    std::fprintf(stderr, "leaderboards: restored %s from %s\n", path.string().c_str(), backup.string().c_str());
  }
  if (trimmed) {
    fs::path backup = path;
    backup += ".oversized.bak";
    for (unsigned i = 1; fs::exists(backup, ec) && !ec; ++i)
      backup = path.string() + ".oversized.bak." + std::to_string(i);
    if (ec || !fs::copy_file(path, backup, fs::copy_options::none, ec)) {
      views_.clear();
      TouchAll();
      if (error) *error = "cannot back up " + path.string() + ": " + ec.message();
      return false;
    }
    std::fprintf(stderr, "leaderboards: trimmed oversized rows; original saved to %s\n",
                 backup.string().c_str());
  }
  return true;
}

#ifdef LARECOMP_RMR_SQLITE
bool Store::LoadSqliteViews(larecomp::online::SqliteDb& db,
                            std::map<uint32_t, View>& out, std::string* error) const {
  out.clear();
  std::string detail;
  larecomp::online::SqliteStatement rows;
  bool ok = false;
  if (!db.Prepare(rows,
      "SELECT view_id, owner, gamertag, updated, reached FROM view_rows;", &detail)) {
    if (error) *error = "cannot read leaderboard rows: " + detail;
    return false;
  }
  for (;;) {
    if (!rows.Step(&ok, &detail)) {
      if (error) *error = "cannot read leaderboard rows: " + detail;
      return false;
    }
    if (!ok) break;
    const uint32_t view_id = static_cast<uint32_t>(rows.ColumnInt(0));
    const uint64_t owner = rows.ColumnU64(1);
    Entry e;
    e.gamertag = rows.ColumnText(2);
    e.updated = rows.ColumnInt(3);
    e.reached = rows.ColumnInt(4);
    larecomp::online::SqliteStatement cells;
    bool cell_ok = false;
    if (!db.Prepare(cells,
        "SELECT attr, type, bits FROM view_cells WHERE view_id = ? AND owner = ?;", &detail) ||
        !cells.BindInt(1, view_id) || !cells.BindU64(2, owner)) {
      if (error) *error = "cannot read leaderboard cells: " + detail;
      return false;
    }
    for (;;) {
      if (!cells.Step(&cell_ok, &detail)) {
        if (error) *error = "cannot read leaderboard cells: " + detail;
        return false;
      }
      if (!cell_ok) break;
      const int64_t attr = cells.ColumnInt(0);
      if (attr < 0 || attr > 0xFFFF) {
        if (error) *error = "invalid leaderboard cell attribute";
        return false;
      }
      e.cells[static_cast<uint16_t>(attr)] = Cell{
          static_cast<uint8_t>(cells.ColumnInt(1)), cells.ColumnInt(2)};
    }
    out[view_id][owner] = std::move(e);
  }
  return true;
}

bool Store::CreateSqliteFile(const fs::path& path, const std::map<uint32_t, View>& views,
                             const std::map<std::string, std::string>& legacy_meta,
                             std::string* error) {
  const fs::path temp = path.string() + ".tmp";
  std::error_code ec;
  fs::remove(temp, ec);
  RemoveSqliteSidecars(temp);
  larecomp::online::SqliteDb db;
  std::string failure;
  auto fail = [&](const std::string& message) {
    failure = message;
    return false;
  };
  size_t wanted_rows = 0, wanted_cells = 0;
  for (const auto& [id, view] : views) {
    (void)id;
    wanted_rows += view.size();
    for (const auto& [owner, e] : view) {
      (void)owner;
      wanted_cells += e.cells.size();
    }
  }
  const bool imported_ok = [&]() -> bool {
    std::string detail;
    if (!db.Open(temp, false, &detail)) return fail("cannot create " + temp.string() + ": " + detail);
    if (!db.Exec(kLbSqliteSchema, &detail)) return fail("cannot create leaderboard schema: " + detail);
    if (!db.Begin(&detail)) return fail("cannot begin leaderboard import: " + detail);
    bool ok = SetMetaInt(db, "schema_version", 1, &detail);
    for (const auto& [key, value] : legacy_meta)
      if (ok) ok = SetMetaText(db, key, value, &detail);
    larecomp::online::SqliteStatement row_insert, cell_delete, cell_insert;
    if (ok) ok = db.Prepare(row_insert,
        "INSERT INTO view_rows(view_id, owner, gamertag, updated, reached)"
        " VALUES (?, ?, ?, ?, ?);", &detail);
    if (ok) ok = db.Prepare(cell_delete,
        "DELETE FROM view_cells WHERE view_id = ? AND owner = ?;", &detail);
    if (ok) ok = db.Prepare(cell_insert,
        "INSERT INTO view_cells(view_id, owner, attr, type, bits) VALUES (?, ?, ?, ?, ?);", &detail);
    for (const auto& [view_id, view] : views) {
      for (const auto& [owner, e] : view) {
        if (ok) {
          row_insert.Reset();
          ok = row_insert.BindInt(1, view_id) && row_insert.BindU64(2, owner) &&
               row_insert.BindText(3, e.gamertag) && row_insert.BindInt(4, e.updated) &&
               row_insert.BindInt(5, e.reached) && row_insert.StepDone(&detail);
        }
        for (const auto& [attr, cell] : e.cells) {
          if (!ok) break;
          cell_insert.Reset();
          ok = cell_insert.BindInt(1, view_id) && cell_insert.BindU64(2, owner) &&
               cell_insert.BindInt(3, attr) && cell_insert.BindInt(4, cell.type) &&
               cell_insert.BindInt(5, cell.bits) && cell_insert.StepDone(&detail);
        }
      }
    }
    if (!ok) {
      db.Rollback();
      return fail("cannot write leaderboard import: " + detail);
    }
    if (!db.Commit(&detail)) return fail("cannot commit leaderboard import: " + detail);

#ifdef LARECOMP_SQLITE_TEST
    if (TestCorruptLbImportVerify() && !views.empty()) {
      std::string ignored;
      db.Exec("UPDATE view_rows SET gamertag = gamertag || '-corrupt';", &ignored);
    }
#endif
    auto scalar = [&](const char* sql, int64_t* out) {
      larecomp::online::SqliteStatement s;
      bool step_ok = false;
      if (!db.Prepare(s, sql, &detail) || !s.Step(&step_ok, &detail) || !step_ok) return false;
      *out = s.ColumnInt(0);
      return true;
    };
    int64_t got_rows = 0, got_cells = 0;
    if (!scalar("SELECT COUNT(*) FROM view_rows;", &got_rows) ||
        !scalar("SELECT COUNT(*) FROM view_cells;", &got_cells)) {
      return fail("leaderboard verification query failed: " + detail);
    }
    if (got_rows != static_cast<int64_t>(wanted_rows) ||
        got_cells != static_cast<int64_t>(wanted_cells)) {
      return fail("leaderboard import verification count mismatch");
    }
    std::map<uint32_t, View> loaded;
    if (!LoadSqliteViews(db, loaded, &detail))
      return fail("leaderboard verification reload failed: " + detail);
    if (loaded != views) return fail("leaderboard import verification field mismatch");
    return true;
  }();
  (void)imported_ok;
  db.Close();
  if (!failure.empty()) {
    RemoveSqliteSidecars(temp);
    fs::remove(temp, ec);
    if (error) *error = failure;
    return false;
  }
  RemoveSqliteSidecars(path);
  RemoveSqliteSidecars(temp);
  if (!larecomp::online::durable_detail::Replace(temp, path)) {
    RemoveSqliteSidecars(temp);
    fs::remove(temp, ec);
    if (error) *error = "cannot move leaderboard import into " + path.string();
    return false;
  }
  if (!larecomp::online::durable_detail::SyncDirectory(path)) {
    fs::remove(path, ec);
    RemoveSqliteSidecars(temp);
    fs::remove(temp, ec);
    if (error) *error = "cannot sync leaderboard import directory";
    return false;
  }
  return true;
}

bool Store::ParseLegacyFile(const fs::path& source,
                            std::map<uint32_t, View>& out,
                            std::vector<uint8_t>& bytes,
                            bool* trimmed,
                            std::string* error,
                            bool* read_failed) const {
  if (read_failed) *read_failed = false;
  out.clear();
  bytes.clear();
  if (trimmed) *trimmed = false;
#ifdef LARECOMP_SQLITE_TEST
  if (!TestUnreadableLegacyFile().empty() &&
      source.string() == TestUnreadableLegacyFile()) {
    if (error) *error = "cannot read " + source.string();
    if (read_failed) *read_failed = true;
    return false;
  }
#endif
  if (!ReadAll(source, bytes)) {
    if (error) *error = "cannot read " + source.string();
    if (read_failed) *read_failed = true;
    return false;
  }
  if (!ParseLegacyBytes(bytes, out, trimmed)) {
    if (error) *error = "invalid legacy leaderboard database";
    return false;
  }
  return true;
}

bool Store::BackupOversizedLegacy(const std::vector<uint8_t>& bytes, std::string* error) const {
  const fs::path primary = dir_ / "leaderboards.db";
  fs::path backup = primary;
  backup += ".oversized.bak";
  std::error_code ec;
  for (unsigned i = 1; fs::exists(backup, ec) && !ec; ++i)
    backup = primary.string() + ".oversized.bak." + std::to_string(i);
  if (ec || !larecomp::online::DurableWrite(backup, bytes, false, false)) {
    if (error) *error = "cannot back up " + primary.string() + ": " + ec.message();
    return false;
  }
  std::fprintf(stderr, "leaderboards: trimmed oversized rows; original saved to %s\n",
               backup.string().c_str());
  return true;
}

bool Store::CheckLegacyUnchanged(std::string* error) {
  struct LegacyCheck {
    const char* name;
    const char* key;
  };
  static constexpr LegacyCheck kFiles[] = {
      {"leaderboards.db", "leaderboards_db"},
      {"leaderboards.db.bak", "leaderboards_db_bak"},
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
                 " differs from what leaderboards.sqlite3 was imported from; move leaderboards.sqlite3 aside to import again, or move " +
                 check.name + " aside to keep the SQLite data";
      }
      return false;
    }
  }
  return true;
}

bool Store::OpenSqlite(std::string* error) {
  const fs::path db_path = dir_ / "leaderboards.sqlite3";
  const fs::path legacy = dir_ / "leaderboards.db";
  const fs::path backup = dir_ / "leaderboards.db.bak";
  std::error_code ec;
  const bool db_exists = fs::exists(db_path, ec);
  if (ec) { if (error) *error = "cannot inspect " + db_path.string() + ": " + ec.message(); return false; }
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
      if ((legacy_exists && !add_meta("leaderboards_db", legacy)) ||
          (backup_exists && !add_meta("leaderboards_db_bak", backup))) {
        if (error) *error = "cannot read legacy leaderboard files for import hashing";
        return false;
      }
      std::string first_error, second_error;
      std::map<uint32_t, View> views;
      std::vector<uint8_t> bytes;
      bool trimmed = false;
      bool parsed = false;
      bool used_backup = false;
      if (legacy_exists) {
        bool primary_read_failed = false;
        parsed = ParseLegacyFile(legacy, views, bytes, &trimmed, &first_error,
                                 &primary_read_failed);
        if (!parsed && primary_read_failed) {
          if (error) *error = first_error;
          return false;
        }
      }
      if (!parsed && backup_exists) {
        parsed = ParseLegacyFile(backup, views, bytes, &trimmed, &second_error);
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
                       "leaderboards: imported leaderboards.db from leaderboards.db.bak after leaderboards.db could not be parsed\n");
        } else {
          std::fprintf(stderr,
                       "leaderboards: imported leaderboards.db from leaderboards.db.bak (leaderboards.db is missing)\n");
        }
      }
      if (!CreateSqliteFile(db_path, views, legacy_meta, error)) return false;
      if (trimmed) {
        if (!BackupOversizedLegacy(bytes, error)) {
          std::error_code cleanup_ec;
          fs::remove(db_path, cleanup_ec);
          RemoveSqliteSidecars(db_path);
          return false;
        }
      }
    } else {
      if (!CreateSqliteFile(db_path, {}, {}, error)) return false;
    }
  }
  delete db_;
  db_ = new larecomp::online::SqliteDb();
  if (!db_->Open(db_path, true, error)) {
    delete db_;
    db_ = nullptr;
    return false;
  }
  if (!db_->Exec(kLbDeletedSchema, error)) {
    delete db_;
    db_ = nullptr;
    return false;
  }
  if (!LoadSqlite(error)) {
    delete db_;
    db_ = nullptr;
    return false;
  }
  if (!CheckLegacyUnchanged(error)) {
    delete db_;
    db_ = nullptr;
    return false;
  }
  last_prune_day_ = -1;
  PruneAddressDailyLocked(NowSec() / 86400);
  return true;
}

bool Store::LoadSqlite(std::string* error) {
  std::map<uint32_t, View> views;
  if (!LoadSqliteViews(*db_, views, error)) return false;
  views_ = std::move(views);
  TouchAll();
  return true;
}

bool Store::SaveWriteSqlite(uint32_t view, uint64_t owner, const Entry& e,
                            const std::string& address, int64_t day, bool new_row,
                            std::string* error) {
  if (!db_) {
    if (error) *error = "database is not open";
    return false;
  }
  std::string detail;
#ifdef LARECOMP_SQLITE_TEST
  if (larecomp::online::SqliteTestSmallCache() &&
      !db_->Exec("PRAGMA cache_size=1;", &detail)) {
    if (error) *error = detail;
    return false;
  }
#endif
  if (!db_->Begin(&detail)) {
    if (error) *error = detail;
    return false;
  }
  bool ok = true;
  larecomp::online::SqliteStatement row;
  if (!db_->Prepare(row,
      "INSERT INTO view_rows(view_id, owner, gamertag, updated, reached) VALUES (?, ?, ?, ?, ?)"
      " ON CONFLICT(view_id, owner) DO UPDATE SET gamertag=excluded.gamertag,"
      " updated=excluded.updated, reached=excluded.reached;", &detail)) {
    ok = false;
  } else if (!row.BindInt(1, view) || !row.BindU64(2, owner) || !row.BindText(3, e.gamertag) ||
             !row.BindInt(4, e.updated) || !row.BindInt(5, e.reached) || !row.StepDone(&detail)) {
    ok = false;
  }
  larecomp::online::SqliteStatement del;
  if (ok && (!db_->Prepare(del, "DELETE FROM view_cells WHERE view_id = ? AND owner = ?;", &detail) ||
             !del.BindInt(1, view) || !del.BindU64(2, owner) || !del.StepDone(&detail))) {
    ok = false;
  }
  larecomp::online::SqliteStatement cell;
  if (ok && !db_->Prepare(cell,
      "INSERT INTO view_cells(view_id, owner, attr, type, bits) VALUES (?, ?, ?, ?, ?);", &detail)) {
    ok = false;
  }
  for (const auto& [attr, c] : e.cells) {
    if (!ok) break;
    cell.Reset();
    if (!cell.BindInt(1, view) || !cell.BindU64(2, owner) || !cell.BindInt(3, attr) ||
        !cell.BindInt(4, c.type) || !cell.BindInt(5, c.bits) || !cell.StepDone(&detail)) {
      ok = false;
    }
  }
  if (ok && new_row && !address.empty()) {
    for (const std::string& key : {address, OwnerDailyKey(owner)}) {
      larecomp::online::SqliteStatement counter;
      if (!db_->Prepare(counter,
          "INSERT INTO address_daily(address, day, new_rows) VALUES (?, ?, 1)"
          " ON CONFLICT(address, day) DO UPDATE SET new_rows = new_rows + 1;",
          &detail) ||
          !counter.BindText(1, key) || !counter.BindInt(2, day) ||
          !counter.StepDone(&detail)) {
        ok = false;
        break;
      }
    }
  }
  if (!ok) {
    db_->Rollback();
    if (error) *error = detail.empty() ? "SQLite write failed" : detail;
    return false;
  }
#ifdef LARECOMP_SQLITE_TEST
  if (!TestPauseLbWrite().empty()) {
    std::ofstream marker(TestPauseLbWrite(), std::ios::binary);
    marker << "leaderboard write ready\n";
    marker.flush();
    marker.close();
    std::this_thread::sleep_for(std::chrono::seconds(30));
  }
#endif
  if (!db_->Commit(&detail)) {
    if (error) *error = detail.empty() ? "SQLite commit failed" : detail;
    return false;
  }
  return true;
}

bool Store::DropSqliteBefore(uint32_t view, int64_t before, size_t* dropped, std::string* error) {
  (void)dropped;
  if (!db_) {
    if (error) *error = "database is not open";
    return false;
  }
  std::string detail;
  if (!db_->Begin(&detail)) {
    if (error) *error = detail;
    return false;
  }
  bool ok = true;
  larecomp::online::SqliteStatement cells;
  if (!db_->Prepare(cells,
      "DELETE FROM view_cells WHERE view_id = ? AND owner IN"
      " (SELECT owner FROM view_rows WHERE view_id = ? AND updated < ?);", &detail) ||
      !cells.BindInt(1, view) || !cells.BindInt(2, view) || !cells.BindInt(3, before) ||
      !cells.StepDone(&detail)) {
    ok = false;
  }
  larecomp::online::SqliteStatement rows;
  if (ok && (!db_->Prepare(rows,
      "DELETE FROM view_rows WHERE view_id = ? AND updated < ?;", &detail) ||
      !rows.BindInt(1, view) || !rows.BindInt(2, before) || !rows.StepDone(&detail))) {
    ok = false;
  }
  if (!ok) {
    db_->Rollback();
    if (error) *error = detail.empty() ? "SQLite delete failed" : detail;
    return false;
  }
  if (!db_->Commit(&detail)) {
    if (error) *error = detail.empty() ? "SQLite commit failed" : detail;
    return false;
  }
  return true;
}

bool Store::DeleteRowSqlite(uint32_t view, uint64_t owner, std::string* error) {
  if (!db_) {
    if (error) *error = "database is not open";
    return false;
  }
  std::string detail;
  if (!db_->Begin(&detail)) {
    if (error) *error = detail;
    return false;
  }
  auto exec = [&](larecomp::online::SqliteStatement& s) {
    s.Reset();
    return s.BindInt(1, view) && s.BindU64(2, owner) && s.StepDone(&detail);
  };
  larecomp::online::SqliteStatement clear_cells, clear_row, copy_row, copy_cells, del_cells,
      del_row;
  bool ok = db_->Prepare(clear_cells,
      "DELETE FROM deleted_view_cells WHERE view_id = ? AND owner = ?;", &detail) &&
      exec(clear_cells);
  if (ok && !(db_->Prepare(clear_row,
      "DELETE FROM deleted_view_rows WHERE view_id = ? AND owner = ?;", &detail) &&
      exec(clear_row))) {
    ok = false;
  }
  if (ok) ok = db_->Prepare(copy_row,
      "INSERT INTO deleted_view_rows(view_id, owner, gamertag, updated, reached)"
      " SELECT view_id, owner, gamertag, updated, reached FROM view_rows"
      " WHERE view_id = ? AND owner = ?;", &detail) &&
      exec(copy_row) && sqlite3_changes(db_->handle()) > 0;
  if (!ok) {
    if (detail.empty()) detail = "leaderboard row not found in SQLite";
  }
  if (ok && !(db_->Prepare(copy_cells,
      "INSERT INTO deleted_view_cells(view_id, owner, attr, type, bits)"
      " SELECT view_id, owner, attr, type, bits FROM view_cells"
      " WHERE view_id = ? AND owner = ?;", &detail) && exec(copy_cells))) {
    ok = false;
  }
  if (ok && !(db_->Prepare(del_cells,
      "DELETE FROM view_cells WHERE view_id = ? AND owner = ?;", &detail) &&
      exec(del_cells))) ok = false;
  if (ok && !(db_->Prepare(del_row,
      "DELETE FROM view_rows WHERE view_id = ? AND owner = ?;", &detail) &&
      exec(del_row))) ok = false;
  if (!ok) {
    db_->Rollback();
    if (error) *error = detail.empty() ? "SQLite delete failed" : detail;
    return false;
  }
  if (!db_->Commit(&detail)) {
    if (error) *error = detail.empty() ? "SQLite commit failed" : detail;
    return false;
  }
  return true;
}

bool Store::ReadDeletedRowSqlite(uint32_t view, uint64_t owner, Entry* out,
                                 std::string* error) const {
  if (!db_) {
    if (error) *error = "database is not open";
    return false;
  }
  std::string detail;
  larecomp::online::SqliteStatement row;
  bool ok = false;
  if (!db_->Prepare(row,
      "SELECT gamertag, updated, reached FROM deleted_view_rows"
      " WHERE view_id = ? AND owner = ?;", &detail) ||
      !row.BindInt(1, view) || !row.BindU64(2, owner) ||
      !row.Step(&ok, &detail)) {
    if (error) *error = detail.empty() ? "cannot read deleted leaderboard row" : detail;
    return false;
  }
  if (!ok) {
    if (error) *error = "deleted leaderboard row not found";
    return false;
  }
  Entry e;
  e.gamertag = row.ColumnText(0);
  e.updated = row.ColumnInt(1);
  e.reached = row.ColumnInt(2);
  row.Finalize();
  larecomp::online::SqliteStatement cells;
  if (!db_->Prepare(cells,
      "SELECT attr, type, bits FROM deleted_view_cells"
      " WHERE view_id = ? AND owner = ?;", &detail) ||
      !cells.BindInt(1, view) || !cells.BindU64(2, owner)) {
    if (error) *error = detail.empty() ? "cannot read deleted leaderboard cells" : detail;
    return false;
  }
  for (;;) {
    if (!cells.Step(&ok, &detail)) {
      if (error) *error = detail.empty() ? "cannot read deleted leaderboard cells" : detail;
      return false;
    }
    if (!ok) break;
    const int64_t attr = cells.ColumnInt(0);
    if (attr < 0 || attr > 0xFFFF) {
      if (error) *error = "invalid deleted leaderboard cell attribute";
      return false;
    }
    e.cells[static_cast<uint16_t>(attr)] = Cell{
        static_cast<uint8_t>(cells.ColumnInt(1)), cells.ColumnInt(2)};
  }
  *out = std::move(e);
  return true;
}

bool Store::RestoreRowSqlite(uint32_t view, uint64_t owner, const Entry& e,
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
  bool ok = true;
  larecomp::online::SqliteStatement insert_row;
  if (!db_->Prepare(insert_row,
      "INSERT INTO view_rows(view_id, owner, gamertag, updated, reached)"
      " VALUES (?, ?, ?, ?, ?);", &detail) ||
      !insert_row.BindInt(1, view) || !insert_row.BindU64(2, owner) ||
      !insert_row.BindText(3, e.gamertag) || !insert_row.BindInt(4, e.updated) ||
      !insert_row.BindInt(5, e.reached) || !insert_row.StepDone(&detail)) {
    ok = false;
  }
  larecomp::online::SqliteStatement insert_cell;
  if (ok && !db_->Prepare(insert_cell,
      "INSERT INTO view_cells(view_id, owner, attr, type, bits) VALUES (?, ?, ?, ?, ?);",
      &detail)) {
    ok = false;
  }
  for (const auto& [attr, cell] : e.cells) {
    if (!ok) break;
    insert_cell.Reset();
    if (!insert_cell.BindInt(1, view) || !insert_cell.BindU64(2, owner) ||
        !insert_cell.BindInt(3, attr) || !insert_cell.BindInt(4, cell.type) ||
        !insert_cell.BindInt(5, cell.bits) || !insert_cell.StepDone(&detail))
      ok = false;
  }
  larecomp::online::SqliteStatement del_cells, del_row;
  if (ok && !(db_->Prepare(del_cells,
      "DELETE FROM deleted_view_cells WHERE view_id = ? AND owner = ?;", &detail) &&
      del_cells.BindInt(1, view) && del_cells.BindU64(2, owner) &&
      del_cells.StepDone(&detail))) ok = false;
  if (ok && !(db_->Prepare(del_row,
      "DELETE FROM deleted_view_rows WHERE view_id = ? AND owner = ?;", &detail) &&
      del_row.BindInt(1, view) && del_row.BindU64(2, owner) &&
      del_row.StepDone(&detail))) ok = false;
  if (!ok) {
    db_->Rollback();
    if (error) *error = detail.empty() ? "SQLite restore failed" : detail;
    return false;
  }
  if (!db_->Commit(&detail)) {
    if (error) *error = detail.empty() ? "SQLite commit failed" : detail;
    return false;
  }
  return true;
}
#endif

}  // namespace lb
