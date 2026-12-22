#pragma once
//
// Leaderboard database: one row per player per stats view.
//
//   leaderboards.sqlite3  server storage: views, rows and cells in SQLite
//   leaderboards.db       local-mode database, rewritten atomically after each
//                         write (and the legacy file imported by a server's
//                         first start)
//
// The same class backs the standalone server and the in-process local mode, so
// both behave the same:
//   - a write only touches the requester's row (the owner key comes from the
//     requester's token, never from the request), and aggregates each column
//     with the rule the request carries;
//   - rows rank by the view's rating column (attribute 0xFFFE), highest first;
//     ties go to whoever reached that rating first;
//   - a pivot read returns the window of rows around the pivot, nothing when
//     the pivot has no row in that view.
//

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "lb_protocol.h"

namespace larecomp::online {
class SqliteDb;
}

namespace lb {

#ifdef LARECOMP_SQLITE_TEST
// Test-only: when non-empty, a leaderboard write commits only after writing
// this marker, so a child can be killed before the SQLite commit.
inline std::string& TestPauseLbWrite() {
  static std::string marker;
  return marker;
}
inline bool& TestCorruptLbImportVerify() {
  static bool enabled = false;
  return enabled;
}
// Test-only: ParseLegacyFile reports a read failure for this exact path.
inline std::string& TestUnreadableLegacyFile() {
  static std::string path;
  return path;
}
#endif

inline constexpr uint32_t kDefaultNewRowsPerOwnerDay = 500;
inline constexpr uint32_t kDefaultNewRowsPerAddressDay = 25000;

class Store {
 public:
  struct Limits {
    uint64_t max_views = 1024;
    uint64_t max_rows = 200000;
    uint64_t max_bytes = 64ull * 1024 * 1024;
    // One address can be a carrier-grade NAT with dozens of players behind it,
    // so the address ceiling is 50 players' worth of the per-owner limit.
    uint32_t new_rows_per_address_day = kDefaultNewRowsPerAddressDay;
    uint32_t new_rows_per_owner_day = kDefaultNewRowsPerOwnerDay;
    uint32_t quota_alert_percent = 85;
  };
  struct Usage {
    uint64_t views = 0;
    uint64_t rows = 0;
    uint64_t bytes = 0;
    uint64_t max_views = 1024;
    uint64_t max_rows = 200000;
    uint64_t max_bytes = 64ull * 1024 * 1024;
    uint32_t quota_alert_percent = 85;
    bool quota_alert = false;
  };

  explicit Store(std::filesystem::path dir);
  ~Store();

  // Loads the database (or starts empty). False when the directory cannot be
  // created or an existing database is unreadable.
  bool Open(std::string* error);

  void SetLimits(const Limits& limits);
  Limits limits() const;
  Usage usage();
  void SetClock(std::function<int64_t()> clock);

  Response Handle(const Request& req, std::string* log_line = nullptr,
                  const std::string& address = "");

  // Decode, handle, encode: what both the server and the local client run.
  std::vector<uint8_t> HandleWire(const std::vector<uint8_t>& body,
                                  std::string* log_line = nullptr,
                                  const std::string& address = "");

  using OwnerTokenCheck =
      std::function<bool(uint64_t owner, const rmr::Token& token, bool legacy_row,
                         std::string* log_line)>;
  using OwnerTokenPin = OwnerTokenCheck;
  // Server hooks: check verifies a token against the shared owner pin read-only
  // after validation and caps, before the leaderboard mutex is taken; pin
  // commits a first-use pin only after the row is saved, outside that mutex.
  void AttachOwnerTokenCheck(OwnerTokenCheck check);
  void AttachOwnerTokenPin(OwnerTokenPin pin);

  std::string Summary();
  // How many times the summary line and a view's ranking were computed rather
  // than served from the cache (for tests of the cache).
  uint64_t summary_builds();
  uint64_t rank_builds();
  bool SaveNow();
  const std::filesystem::path& dir() const { return dir_; }

  // Online Tournament support (tournament_awards.cpp). The best `n` owners of
  // `view` whose row was last written in [from, to), in rank order.
  std::vector<uint64_t> TopWrittenBetween(uint32_t view, size_t n, int64_t from, int64_t to);
  // Drops the rows of `view` last written before `before` (a tournament slot
  // coming round again starts empty). Returns how many went.
  size_t DropWrittenBefore(uint32_t view, int64_t before);

  // Loopback admin: archive and restore one leaderboard row.
  bool AdminDeleteRow(uint32_t view, uint64_t owner, std::string* log = nullptr);
  bool AdminRestoreRow(uint32_t view, uint64_t owner, std::string* log = nullptr);

 private:
  struct Cell {
    uint8_t type = 0;
    int64_t bits = 0;
    bool operator==(const Cell&) const = default;
  };
  struct Entry {
    std::string gamertag;
    int64_t updated = 0;
    int64_t reached = 0;  // when the current rating was first reached (tie break)
    std::map<uint16_t, Cell> cells;
    bool operator==(const Entry&) const = default;
  };
  using View = std::map<uint64_t, Entry>;  // owner key -> row

  // Owners of `view` in rank order.
  std::vector<uint64_t> Ranked(const View& view) const;
  // The order of a view, the position of each owner in it. Cached until a
  // write, a drop, an admin change or a load touches the view.
  struct RankCache {
    std::vector<uint64_t> order;
    std::unordered_map<uint64_t, size_t> position;
  };
  const RankCache& RankedCached(uint32_t view_id, const View& view);
  // Every change to views_ calls one of these under mutex_.
  void Touch(uint32_t view_id);
  void TouchAll();
  size_t UnrankableRowsLocked() const;
  Row MakeRow(uint64_t owner, const Entry& e, uint32_t rank) const;
  uint64_t RowBytes(const Entry& e) const;
  uint64_t FullBytesLocked() const;
  uint64_t TotalBytesLocked() const;
  int64_t NowSec() const;
  void PruneAddressDailyLocked(int64_t day);
  Response AddressLimitRefusalLocked(const std::string& address, uint64_t owner, int64_t day,
                                     std::string& log);
  void CheckQuotaAlertLocked(std::string* log);

  Response PrepareWriteLocked(const Request& req, uint64_t owner, const std::string& address,
                              std::string& log, Entry* entry, bool* had_entry,
                              bool* had_view, int64_t* day, uint64_t* new_bytes,
                              int64_t now);
  Response Write(const Request& req, uint64_t owner, std::string& log,
                 const std::string& address, bool* had_entry_out = nullptr);
  bool Save();
  bool Load(std::string* error);
#ifdef LARECOMP_RMR_SQLITE
  bool OpenSqlite(std::string* error);
  bool LoadSqlite(std::string* error);
  bool CreateSqliteFile(const std::filesystem::path& path,
                        const std::map<uint32_t, View>& views,
                        const std::map<std::string, std::string>& legacy_meta,
                        std::string* error);
  bool ParseLegacyFile(const std::filesystem::path& source,
                       std::map<uint32_t, View>& out,
                       std::vector<uint8_t>& bytes,
                       bool* trimmed,
                       std::string* error,
                       bool* read_failed = nullptr) const;
  bool BackupOversizedLegacy(const std::vector<uint8_t>& bytes, std::string* error) const;
  bool CheckLegacyUnchanged(std::string* error);
  bool SaveWriteSqlite(uint32_t view, uint64_t owner, const Entry& e,
                       const std::string& address, int64_t day, bool new_row,
                       std::string* error);
  bool DropSqliteBefore(uint32_t view, int64_t before, size_t* dropped, std::string* error);
  bool DeleteRowSqlite(uint32_t view, uint64_t owner, std::string* error);
  bool RestoreRowSqlite(uint32_t view, uint64_t owner, const Entry& e, std::string* error);
  bool ReadDeletedRowSqlite(uint32_t view, uint64_t owner, Entry* out, std::string* error) const;
  bool LoadSqliteViews(larecomp::online::SqliteDb& db,
                       std::map<uint32_t, View>& out, std::string* error) const;
  bool ParseLegacyBytes(const std::vector<uint8_t>& bytes,
                        std::map<uint32_t, View>& out, bool* trimmed) const;
  larecomp::online::SqliteDb* db_ = nullptr;
#else
  bool ParseLegacyBytes(const std::vector<uint8_t>& bytes,
                        std::map<uint32_t, View>& out, bool* trimmed) const;
#endif

  std::filesystem::path dir_;
  // Lock order: lb::Store::mutex_ must never call into rmr::Store while held.
  // The owner-token check and post-save pin run in Handle() outside this mutex;
  // rmr's tournament calls may take lb::Store::mutex_ while holding
  // rmr::Store::mutex_.
  std::mutex mutex_;
  std::map<uint32_t, View> views_;
  std::map<uint32_t, RankCache> rank_cache_;
  std::string summary_cache_;
  bool summary_valid_ = false;
  uint64_t summary_builds_ = 0;
  uint64_t rank_builds_ = 0;
  uint64_t total_bytes_ = 0;
  Limits limits_;
  std::function<int64_t()> clock_;
  bool quota_alert_latched_ = false;
  int64_t last_prune_day_ = -1;
  OwnerTokenCheck owner_token_check_;
  OwnerTokenPin owner_token_pin_;
  std::string save_error_;
};

}  // namespace lb
