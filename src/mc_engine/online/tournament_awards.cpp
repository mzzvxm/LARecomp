#include "tournament_awards.h"

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sstream>
#include <system_error>
#include <utility>

#include "leaderboards/lb_store.h"
#include "durable_file.h"
#ifdef LARECOMP_RMR_SQLITE
#include "sqlite_store.h"
#ifdef LARECOMP_SQLITE_TEST
#include <thread>
#endif
#endif

namespace tournament {
namespace {

namespace fs = std::filesystem;

constexpr char kWeeksFile[] = "tournament_weeks.txt";
constexpr char kAwardsFile[] = "tournament_awards.txt";

std::string Hex64(uint64_t v) {
  char buf[24];
  std::snprintf(buf, sizeof(buf), "%016" PRIX64, v);
  return buf;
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

constexpr const char* kTournamentSqliteSchema =
    "CREATE TABLE IF NOT EXISTS meta (key TEXT PRIMARY KEY, value INTEGER NOT NULL);"
    "CREATE TABLE IF NOT EXISTS weeks ("
    " week INTEGER PRIMARY KEY, slot INTEGER NOT NULL, starts INTEGER NOT NULL,"
    " ends INTEGER NOT NULL, prize_first INTEGER NOT NULL, prize_podium INTEGER NOT NULL,"
    " podium INTEGER NOT NULL, settled INTEGER NOT NULL);"
    "CREATE TABLE IF NOT EXISTS awards (owner BLOB PRIMARY KEY, mask INTEGER NOT NULL);"
    "INSERT OR IGNORE INTO meta(key, value) VALUES ('schema_version', 1);";
#endif

}  // namespace

Awards::Awards(fs::path dir) : dir_(std::move(dir)) {}

Awards::~Awards() {
#ifdef LARECOMP_RMR_SQLITE
  delete db_;
  db_ = nullptr;
#endif
}

bool Awards::ParseWeeksText(const std::string& text, std::map<uint32_t, Week>& out) const {
  std::map<uint32_t, Week> parsed;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
    std::istringstream ss(line);
    Week w;
    int settled = 0;
    if (ss >> w.week >> w.slot >> w.starts >> w.ends >> w.prize_first >> w.prize_podium >> w.podium >> settled) {
      ss >> std::ws;
      if (!ss.eof()) return false;
      w.settled = settled >= 2 || (settled == 1 && StatsViewForSlot(w.slot) == w.slot);
      parsed[w.week] = w;
    } else return false;
  }
  out = std::move(parsed);
  return true;
}

bool Awards::ParseAwardsText(const std::string& text, std::map<uint64_t, uint32_t>& out) const {
  std::map<uint64_t, uint32_t> parsed;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
    std::istringstream ss(line);
    std::string owner_hex;
    uint32_t mask = 0;
    if (!(ss >> owner_hex >> mask)) return false;
    ss >> std::ws;
    if (!ss.eof()) return false;
    char* end = nullptr;
    const uint64_t owner = std::strtoull(owner_hex.c_str(), &end, 16);
    if (!*owner_hex.c_str() || *end || !owner) return false;
    parsed[owner] |= mask & kRewardsKnown;
  }
  out = std::move(parsed);
  return true;
}

void Awards::Load() {
  if (loaded_) return;
#ifdef LARECOMP_RMR_SQLITE
  std::string error;
  if (!OpenSqlite(&error)) {
    loaded_ = false;
    weeks_.clear();
    awards_.clear();
    std::fprintf(stderr, "tournament: %s\n", error.c_str());
  }
#else
  auto load = [&](const fs::path& path, const auto& parse) {
    fs::path backup = path; backup += ".bak";
    std::error_code ec;
    const bool exists = fs::exists(path, ec);
    if (ec) return false;
    const bool backup_exists = fs::exists(backup, ec);
    if (ec) return false;
    if (!exists && !backup_exists) return true;
    auto read = [&](const fs::path& file, std::string& text) {
      std::ifstream in(file, std::ios::binary);
      if (!in) return false;
      text.assign(std::istreambuf_iterator<char>(in), {});
      return !in.bad() && parse(text);
    };
    std::string text;
    if (exists && read(path, text)) return true;
    if (!backup_exists || !read(backup, text) ||
        !larecomp::online::DurableWrite(path, text, false, false)) {
      std::fprintf(stderr, "tournament: cannot load %s or %s\n", path.string().c_str(), backup.string().c_str());
      return false;
    }
    std::fprintf(stderr, "tournament: restored %s from %s\n", path.string().c_str(), backup.string().c_str());
    return true;
  };
  auto parse_weeks = [&](const std::string& text) {
    return ParseWeeksText(text, weeks_);
  };
  auto parse_awards = [&](const std::string& text) {
    return ParseAwardsText(text, awards_);
  };
  loaded_ = load(dir_ / kWeeksFile, parse_weeks) && load(dir_ / kAwardsFile, parse_awards);
  if (!loaded_) { weeks_.clear(); awards_.clear(); }
#endif
}

bool Awards::Open(std::string* error) {
#ifdef LARECOMP_RMR_SQLITE
  return OpenSqlite(error);
#else
  Load();
  if (!loaded_ && error) *error = "cannot load tournament files";
  return loaded_;
#endif
}

bool Awards::SaveNow(std::string* error, std::string* warning) {
#ifdef LARECOMP_RMR_SQLITE
  if (!db_) {
    if (error) *error = "database is not open";
    return false;
  }
  return db_->Flush(error, warning);
#else
  (void)error;
  (void)warning;
  return true;
#endif
}

bool Awards::SaveWeeks() const {
#ifdef LARECOMP_RMR_SQLITE
  return SaveWeeksSqlite();
#else
  std::string text;
  for (const auto& [n, w] : weeks_) {
    text += std::to_string(w.week) + " " + std::to_string(w.slot) + " " +
            std::to_string(w.starts) + " " + std::to_string(w.ends) + " " +
            std::to_string(w.prize_first) + " " + std::to_string(w.prize_podium) + " " +
            std::to_string(w.podium) + " " + (w.settled ? "2" : "0") + "\n";
  }
  return larecomp::online::DurableWrite(dir_ / kWeeksFile, text);
#endif
}

bool Awards::SaveAwards() const {
#ifdef LARECOMP_RMR_SQLITE
  return SaveSettlementSqlite(true, false);
#else
  std::string text;
  for (const auto& [owner, mask] : awards_) text += Hex64(owner) + " " + std::to_string(mask) + "\n";
  return larecomp::online::DurableWrite(dir_ / kAwardsFile, text);
#endif
}

void Awards::NoteServed(const Definition& d) {
  Load();
  if (!loaded_) return;
  // The weeks that ended before this one began are settled now, before the slot's old rows are dropped below.
  Settle(d.starts, nullptr);
  // Never discard a slot while an ended week still needs its results saved.
  for (const auto& [number, week] : weeks_)
    if (!week.settled && d.starts >= week.ends) return;
  auto it = weeks_.find(d.week);
  if (it != weeks_.end() && !it->second.settled && it->second.slot == d.table_id &&
      it->second.prize_first == d.prize_first && it->second.prize_podium == d.prize_podium &&
      it->second.podium == d.podium) {
    if (boards_) boards_->DropWrittenBefore(StatsViewForSlot(d.table_id), d.starts);
    return;
  }
  if (it != weeks_.end() && it->second.settled) return;  // a closed week never changes
  Week w;
  w.week = d.week;
  w.slot = d.table_id;
  w.starts = d.starts;
  w.ends = d.ends;
  w.prize_first = d.prize_first;
  w.prize_podium = d.prize_podium;
  w.podium = d.podium;
  const bool had_week = it != weeks_.end();
  const Week old = had_week ? it->second : Week{};
  weeks_[d.week] = w;
  if (!SaveWeeks()) {
    if (had_week) weeks_[d.week] = old;
    else weeks_.erase(d.week);
    std::fprintf(stderr, "tournament: cannot save weeks\n");
    return;
  }
  // Times left in this slot from an earlier week are not part of this one.
  if (boards_) boards_->DropWrittenBefore(StatsViewForSlot(d.table_id), d.starts);
}

void Awards::Settle(int64_t now, std::string* log) {
  if (!boards_) return;
  const auto old_weeks = weeks_;
  const auto old_awards = awards_;
  const size_t old_log_size = log ? log->size() : 0;
  bool weeks_changed = false, awards_changed = false;
  for (auto& [n, w] : weeks_) {
    if (w.settled || now < w.ends) continue;
    // A slot's times are in its stats view: the slot itself below 351, slot + 31 from there.
    const std::vector<uint64_t> top =
        boards_->TopWrittenBetween(StatsViewForSlot(w.slot), w.podium ? w.podium : 1, w.starts, w.ends);
    for (size_t i = 0; i < top.size(); ++i) {
      const uint32_t prize = i == 0 ? w.prize_first : w.prize_podium;
      if (!prize) continue;
      uint32_t& mask = awards_[top[i]];
      if ((mask | prize) != mask) awards_changed = true;
      mask |= prize;
    }
    w.settled = true;
    weeks_changed = true;
    if (log) {
      *log += " settled week " + std::to_string(w.week) + " (slot " + std::to_string(w.slot) +
              ", " + std::to_string(top.size()) + " winner(s))";
    }
  }
#ifdef LARECOMP_RMR_SQLITE
  const bool saved = !(awards_changed || weeks_changed) ||
      SaveSettlementSqlite(awards_changed, weeks_changed);
#else
  // Awards go first: if the second write fails, retrying is safe because
  // prizes only add bits. Marking a week settled first could lose prizes.
  const bool saved = !((awards_changed && !SaveAwards()) || (weeks_changed && !SaveWeeks()));
#endif
  if (!saved) {
    weeks_ = old_weeks;
    awards_ = old_awards;
    if (log) { log->resize(old_log_size); *log += " (tournament save failed)"; }
    std::fprintf(stderr, "tournament: cannot save settlement\n");
  }
}

uint32_t Awards::RewardsFor(uint64_t owner, int64_t now, std::string* log) {
  Load();
  if (!loaded_) return 0;
  Settle(now, log);
  auto it = awards_.find(owner);
  return it == awards_.end() ? 0 : it->second;
}

#ifdef LARECOMP_RMR_SQLITE
bool Awards::LoadSqliteState(larecomp::online::SqliteDb& db,
                             std::map<uint32_t, Week>& weeks,
                             std::map<uint64_t, uint32_t>& awards,
                             std::string* error) const {
  weeks.clear();
  awards.clear();
  std::string detail;
  {
    larecomp::online::SqliteStatement s;
    bool ok = false;
    if (!db.Prepare(s,
        "SELECT week, slot, starts, ends, prize_first, prize_podium, podium, settled"
        " FROM weeks;", &detail)) {
      if (error) *error = "cannot read tournament weeks: " + detail;
      return false;
    }
    for (;;) {
      if (!s.Step(&ok, &detail)) {
        if (error) *error = "cannot read tournament weeks: " + detail;
        return false;
      }
      if (!ok) break;
      Week w;
      w.week = static_cast<uint32_t>(s.ColumnInt(0));
      w.slot = static_cast<uint32_t>(s.ColumnInt(1));
      w.starts = s.ColumnInt(2);
      w.ends = s.ColumnInt(3);
      w.prize_first = static_cast<uint32_t>(s.ColumnInt(4));
      w.prize_podium = static_cast<uint32_t>(s.ColumnInt(5));
      w.podium = static_cast<uint32_t>(s.ColumnInt(6));
      w.settled = s.ColumnInt(7) != 0;
      weeks[w.week] = w;
    }
  }
  {
    larecomp::online::SqliteStatement s;
    bool ok = false;
    if (!db.Prepare(s, "SELECT owner, mask FROM awards;", &detail)) {
      if (error) *error = "cannot read tournament awards: " + detail;
      return false;
    }
    for (;;) {
      if (!s.Step(&ok, &detail)) {
        if (error) *error = "cannot read tournament awards: " + detail;
        return false;
      }
      if (!ok) break;
      awards[s.ColumnU64(0)] = static_cast<uint32_t>(s.ColumnInt(1));
    }
  }
  return true;
}

bool Awards::CreateSqliteFile(const fs::path& path,
                              const std::map<uint32_t, Week>& weeks,
                              const std::map<uint64_t, uint32_t>& awards,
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
  const bool imported_ok = [&]() -> bool {
    std::string detail;
    if (!db.Open(temp, false, &detail)) return fail("cannot create " + temp.string() + ": " + detail);
    if (!db.Exec(kTournamentSqliteSchema, &detail))
      return fail("cannot create tournament schema: " + detail);
    if (!db.Begin(&detail)) return fail("cannot begin tournament import: " + detail);
    bool ok = SetMetaInt(db, "schema_version", 1, &detail);
    for (const auto& [key, value] : legacy_meta)
      if (ok) ok = SetMetaText(db, key, value, &detail);
    larecomp::online::SqliteStatement w_insert, a_insert;
    if (ok) ok = db.Prepare(w_insert,
        "INSERT INTO weeks(week, slot, starts, ends, prize_first, prize_podium, podium, settled)"
        " VALUES (?, ?, ?, ?, ?, ?, ?, ?);", &detail);
    if (ok) ok = db.Prepare(a_insert,
        "INSERT INTO awards(owner, mask) VALUES (?, ?);", &detail);
    for (const auto& [number, w] : weeks) {
      if (!ok) break;
      w_insert.Reset();
      ok = w_insert.BindInt(1, w.week) && w_insert.BindInt(2, w.slot) &&
           w_insert.BindInt(3, w.starts) && w_insert.BindInt(4, w.ends) &&
           w_insert.BindInt(5, w.prize_first) && w_insert.BindInt(6, w.prize_podium) &&
           w_insert.BindInt(7, w.podium) && w_insert.BindInt(8, w.settled ? 1 : 0) &&
           w_insert.StepDone(&detail);
      (void)number;
    }
    for (const auto& [owner, mask] : awards) {
      if (!ok) break;
      a_insert.Reset();
      ok = a_insert.BindU64(1, owner) && a_insert.BindInt(2, mask) && a_insert.StepDone(&detail);
    }
    if (!ok) {
      db.Rollback();
      return fail("cannot write tournament import: " + detail);
    }
    if (!db.Commit(&detail)) return fail("cannot commit tournament import: " + detail);
#ifdef LARECOMP_SQLITE_TEST
    if (TestCorruptTournamentImportVerify() && !awards.empty()) {
      std::string ignored;
      db.Exec("UPDATE awards SET mask = 0;", &ignored);
    }
#endif
    auto scalar = [&](const char* sql, int64_t* out) {
      larecomp::online::SqliteStatement s;
      bool step_ok = false;
      if (!db.Prepare(s, sql, &detail) || !s.Step(&step_ok, &detail) || !step_ok) return false;
      *out = s.ColumnInt(0);
      return true;
    };
    int64_t got_weeks = 0, got_awards = 0;
    if (!scalar("SELECT COUNT(*) FROM weeks;", &got_weeks) ||
        !scalar("SELECT COUNT(*) FROM awards;", &got_awards))
      return fail("tournament verification query failed: " + detail);
    if (got_weeks != static_cast<int64_t>(weeks.size()) ||
        got_awards != static_cast<int64_t>(awards.size()))
      return fail("tournament import verification count mismatch");
    std::map<uint32_t, Week> loaded_weeks;
    std::map<uint64_t, uint32_t> loaded_awards;
    if (!LoadSqliteState(db, loaded_weeks, loaded_awards, &detail))
      return fail("tournament verification reload failed: " + detail);
    if (loaded_weeks != weeks || loaded_awards != awards)
      return fail("tournament import verification field mismatch");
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
    if (error) *error = "cannot move tournament import into " + path.string();
    return false;
  }
  if (!larecomp::online::durable_detail::SyncDirectory(path)) {
    fs::remove(path, ec);
    RemoveSqliteSidecars(temp);
    fs::remove(temp, ec);
    if (error) *error = "cannot sync tournament import directory";
    return false;
  }
  return true;
}

bool Awards::CheckLegacyUnchanged(std::string* error) {
  struct LegacyCheck {
    const char* name;
    const char* key;
  };
  static constexpr LegacyCheck kFiles[] = {
      {"tournament_weeks.txt", "tournament_weeks_txt"},
      {"tournament_weeks.txt.bak", "tournament_weeks_txt_bak"},
      {"tournament_awards.txt", "tournament_awards_txt"},
      {"tournament_awards.txt.bak", "tournament_awards_txt_bak"},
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
                 " differs from what tournament.sqlite3 was imported from; move tournament.sqlite3 aside to import again, or move " +
                 check.name + " aside to keep the SQLite data";
      }
      return false;
    }
  }
  return true;
}

bool Awards::OpenSqlite(std::string* error) {
  const fs::path db_path = dir_ / "tournament.sqlite3";
  std::error_code ec;
  const bool db_exists = fs::exists(db_path, ec);
  if (ec) { if (error) *error = "cannot inspect " + db_path.string() + ": " + ec.message(); return false; }
  if (!db_exists) {
    struct LegacyFile { const char* name; const char* key; };
    static constexpr LegacyFile kLegacy[] = {
        {"tournament_weeks.txt", "tournament_weeks_txt"},
        {"tournament_weeks.txt.bak", "tournament_weeks_txt_bak"},
        {"tournament_awards.txt", "tournament_awards_txt"},
        {"tournament_awards.txt.bak", "tournament_awards_txt_bak"},
    };
    std::map<std::string, std::string> legacy_meta;
    for (const auto& file : kLegacy) {
      const fs::path path = dir_ / file.name;
      const bool exists = fs::exists(path, ec);
      if (ec) { if (error) *error = "cannot inspect " + path.string(); return false; }
      if (!exists) continue;
      std::vector<uint8_t> bytes;
      if (!ReadAll(path, bytes)) {
        if (error) *error = "cannot read legacy tournament file " + path.string();
        return false;
      }
      legacy_meta[std::string("legacy_") + file.key + "_size"] = std::to_string(bytes.size());
      legacy_meta[std::string("legacy_") + file.key + "_sha256"] =
          larecomp::online::Sha256Hex(bytes.data(), bytes.size());
    }
    auto read_text = [&](const fs::path& path, std::string* out) {
#ifdef LARECOMP_SQLITE_TEST
      if (!TestUnreadableLegacyFile().empty() &&
          path.string() == TestUnreadableLegacyFile()) return false;
#endif
      std::vector<uint8_t> bytes;
      if (!ReadAll(path, bytes)) return false;
      out->assign(bytes.begin(), bytes.end());
      return true;
    };
    auto load_pair = [&](const char* primary, const char* backup, const char* label,
                         auto parse, auto& out) -> bool {
      const fs::path p = dir_ / primary;
      const fs::path b = dir_ / backup;
      const bool pe = fs::exists(p, ec);
      if (ec) { if (error) *error = "cannot inspect " + p.string(); return false; }
      const bool be = fs::exists(b, ec);
      if (ec) { if (error) *error = "cannot inspect " + b.string(); return false; }
      if (!pe && !be) {
        out.clear();
        return true;
      }
      std::string text;
      if (pe) {
        if (!read_text(p, &text)) {
          if (error) *error = "cannot read legacy tournament " + std::string(label) +
                              " file " + p.string();
          return false;
        }
        if (parse(text, out)) return true;
      }
      out.clear();
      text.clear();
      if (be) {
        if (!read_text(b, &text)) {
          if (error) *error = "cannot read legacy tournament " + std::string(label) +
                              " file " + b.string();
          return false;
        }
      }
      if (be && parse(text, out)) {
        if (pe) {
          std::fprintf(stderr,
                       "tournament: imported %s from %s after %s could not be parsed\n",
                       label, b.string().c_str(), p.string().c_str());
        } else {
          std::fprintf(stderr,
                       "tournament: imported %s from %s (%s is missing)\n",
                       label, b.string().c_str(), p.string().c_str());
        }
        return true;
      }
      if (error) {
        std::string message = "cannot import ";
        if (pe && be) {
          message += p.string() + " (invalid legacy tournament " + label + ") or " +
                     b.string() + " (invalid legacy tournament " + label + ")";
          message += "; repair both files, restore them from a good copy, or move both aside "
                     "to start with an empty tournament";
        } else if (pe) {
          message += p.string() + ": invalid legacy tournament " + label;
          message += "; repair it, restore it from a good copy, or move it aside "
                     "to start with an empty tournament";
        } else {
          message += b.string() + ": invalid legacy tournament " + label;
          message += "; repair it, restore it from a good copy, or move it aside "
                     "to start with an empty tournament";
        }
        *error = message;
      }
      return false;
    };
    std::map<uint32_t, Week> weeks;
    std::map<uint64_t, uint32_t> awards;
    if (!load_pair("tournament_weeks.txt", "tournament_weeks.txt.bak", "weeks",
                   [&](const std::string& text, std::map<uint32_t, Week>& out) {
                     return ParseWeeksText(text, out);
                   }, weeks) ||
        !load_pair("tournament_awards.txt", "tournament_awards.txt.bak", "awards",
                   [&](const std::string& text, std::map<uint64_t, uint32_t>& out) {
                     return ParseAwardsText(text, out);
                   }, awards)) {
      return false;
    }
    if (!CreateSqliteFile(db_path, weeks, awards, legacy_meta, error)) return false;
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
  if (!CheckLegacyUnchanged(error)) {
    delete db_;
    db_ = nullptr;
    loaded_ = false;
    weeks_.clear();
    awards_.clear();
    return false;
  }
  loaded_ = true;
  return true;
}

bool Awards::LoadSqlite(std::string* error) {
  std::map<uint32_t, Week> weeks;
  std::map<uint64_t, uint32_t> awards;
  if (!LoadSqliteState(*db_, weeks, awards, error)) return false;
  weeks_ = std::move(weeks);
  awards_ = std::move(awards);
  loaded_ = true;
  return true;
}

bool Awards::SaveWeeksSqlite() const {
  if (!db_) return false;
  std::string detail;
#ifdef LARECOMP_SQLITE_TEST
  if (larecomp::online::SqliteTestSmallCache() &&
      !db_->Exec("PRAGMA cache_size=1;", &detail)) {
    std::fprintf(stderr, "tournament: cannot save weeks: %s\n", detail.c_str());
    return false;
  }
#endif
  if (!db_->Begin(&detail)) {
    std::fprintf(stderr, "tournament: cannot save weeks: %s\n", detail.c_str());
    return false;
  }
  bool ok = true;
  larecomp::online::SqliteStatement del;
  if (!db_->Prepare(del, "DELETE FROM weeks;", &detail) || !del.StepDone(&detail)) ok = false;
  larecomp::online::SqliteStatement insert;
  if (ok && !db_->Prepare(insert,
      "INSERT INTO weeks(week, slot, starts, ends, prize_first, prize_podium, podium, settled)"
      " VALUES (?, ?, ?, ?, ?, ?, ?, ?);", &detail)) ok = false;
  for (const auto& [number, w] : weeks_) {
    if (!ok) break;
    insert.Reset();
    ok = insert.BindInt(1, w.week) && insert.BindInt(2, w.slot) &&
         insert.BindInt(3, w.starts) && insert.BindInt(4, w.ends) &&
         insert.BindInt(5, w.prize_first) && insert.BindInt(6, w.prize_podium) &&
         insert.BindInt(7, w.podium) && insert.BindInt(8, w.settled ? 1 : 0) &&
         insert.StepDone(&detail);
    (void)number;
  }
  if (!ok) {
    db_->Rollback();
    std::fprintf(stderr, "tournament: cannot save weeks: %s\n", detail.c_str());
    return false;
  }
#ifdef LARECOMP_SQLITE_TEST
  if (!TestPauseTournamentWrite().empty()) {
    std::ofstream marker(TestPauseTournamentWrite(), std::ios::binary);
    marker << "tournament weeks ready\n";
    marker.flush();
    marker.close();
    std::this_thread::sleep_for(std::chrono::seconds(30));
  }
#endif
  if (!db_->Commit(&detail)) {
    std::fprintf(stderr, "tournament: cannot save weeks: %s\n", detail.c_str());
    return false;
  }
  return true;
}

bool Awards::SaveSettlementSqlite(bool awards_changed, bool weeks_changed) const {
  if (!db_) return false;
  std::string detail;
#ifdef LARECOMP_SQLITE_TEST
  if (larecomp::online::SqliteTestSmallCache() &&
      !db_->Exec("PRAGMA cache_size=1;", &detail)) {
    std::fprintf(stderr, "tournament: cannot save settlement: %s\n", detail.c_str());
    return false;
  }
#endif
  if (!db_->Begin(&detail)) {
    std::fprintf(stderr, "tournament: cannot save settlement: %s\n", detail.c_str());
    return false;
  }
  bool ok = true;
  if (awards_changed) {
    larecomp::online::SqliteStatement del;
    if (!db_->Prepare(del, "DELETE FROM awards;", &detail) || !del.StepDone(&detail)) {
      ok = false;
    }
    larecomp::online::SqliteStatement insert;
    if (ok && !db_->Prepare(insert,
        "INSERT INTO awards(owner, mask) VALUES (?, ?);", &detail)) ok = false;
    for (const auto& [owner, mask] : awards_) {
      if (!ok) break;
      insert.Reset();
      ok = insert.BindU64(1, owner) && insert.BindInt(2, mask) && insert.StepDone(&detail);
    }
  }
  if (ok && weeks_changed) {
    larecomp::online::SqliteStatement del;
    if (!db_->Prepare(del, "DELETE FROM weeks;", &detail) || !del.StepDone(&detail)) {
      ok = false;
    }
    larecomp::online::SqliteStatement insert;
    if (ok && !db_->Prepare(insert,
        "INSERT INTO weeks(week, slot, starts, ends, prize_first, prize_podium, podium, settled)"
        " VALUES (?, ?, ?, ?, ?, ?, ?, ?);", &detail)) ok = false;
    for (const auto& [number, w] : weeks_) {
      if (!ok) break;
      insert.Reset();
      ok = insert.BindInt(1, w.week) && insert.BindInt(2, w.slot) &&
           insert.BindInt(3, w.starts) && insert.BindInt(4, w.ends) &&
           insert.BindInt(5, w.prize_first) && insert.BindInt(6, w.prize_podium) &&
           insert.BindInt(7, w.podium) && insert.BindInt(8, w.settled ? 1 : 0) &&
           insert.StepDone(&detail);
      (void)number;
    }
  }
  if (!ok) {
    db_->Rollback();
    std::fprintf(stderr, "tournament: cannot save settlement: %s\n", detail.c_str());
    return false;
  }
#ifdef LARECOMP_SQLITE_TEST
  if (!TestPauseTournamentWrite().empty()) {
    std::ofstream marker(TestPauseTournamentWrite(), std::ios::binary);
    marker << "tournament settlement ready\n";
    marker.flush();
    marker.close();
    std::this_thread::sleep_for(std::chrono::seconds(30));
  }
#endif
  if (!db_->Commit(&detail)) {
    std::fprintf(stderr, "tournament: cannot save settlement: %s\n", detail.c_str());
    return false;
  }
  return true;
}
#endif

}  // namespace tournament
