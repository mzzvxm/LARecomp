#pragma once
//
// Rate My Ride database: the records, who rated what, and the uploaded files.
//
// One directory holds everything:
//   rmr.sqlite3      server records, ratings and counters (SQLite, WAL)
//   rmr.db           local-mode records + ratings, rewritten atomically (and
//                    the legacy file imported on a server's first start)
//   files/<id>.car   serialized CarConfig the game downloads to show a ride
//   files/<id>.jpg   the two snapshots taken at upload (kept for a future site)
//
// The same class backs the standalone server and the in-process local mode, so
// both behave identically. Rules the game relies on:
//   - one ride per player; uploading again replaces it and resets its ratings
//     ("your current vehicle ranking will be lost", RMR_ChangeRideConf_desc);
//   - a player rates a ride once, re-rating replaces the old score, and nobody
//     rates their own ride;
//   - only rides rated at least `min_ratings` times are ranked (the game sends 3);
//   - "rate rides" never offers the requester's own ride, prefers rides the
//     requester has not rated yet, and honors the owned-DLC mask;
//   - a user-data write from anyone but the owner is a purchase: it only counts
//     the sale (times purchased, reward owed to the owner), and only while the
//     ride is for sale.
//

#include <cstdint>
#include <array>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include "rmr_protocol.h"
#include "../tournament_awards.h"

namespace lb {
class Store;
}

namespace larecomp::online {
class SqliteDb;
}

namespace rmr {

#ifdef LARECOMP_RMR_SQLITE
// Lowercase hex BLAKE2b-256 of the 16-byte player token: the stable
// opaque key used by canonical "key" bans without storing the token.
std::string TokenKeyHex(const Token& token);
#endif

#ifdef LARECOMP_SQLITE_TEST
// Test-only: when non-empty, Upload writes this marker after the ride files
// are on disk and pauses before the database commit.
inline std::string& TestPauseAfterStoreFiles() {
  static std::string marker;
  return marker;
}
inline bool& TestCorruptImportVerify() {
  static bool enabled = false;
  return enabled;
}
// Test-only: ParseLegacy reports a read failure for this exact path.
inline std::string& TestUnreadableLegacyFile() {
  static std::string path;
  return path;
}
// Test-only: called just before the SQLite commit after admin delete/restore
// moved the ride files. A thrown exception models a crash at that point.
inline std::function<void()>& TestRmrAdminCommitHook() {
  static std::function<void()> hook;
  return hook;
}
#endif

inline constexpr uint32_t kDefaultNewRidesPerOwnerDay = 20;
inline constexpr uint32_t kDefaultWritesPerOwnerDay = 50;
inline constexpr uint32_t kDefaultRatingsPerOwnerDay = 500;
inline constexpr uint32_t kDefaultNewRidesPerAddressDay = 1000;
inline constexpr uint32_t kDefaultWritesPerAddressDay = 2500;
inline constexpr uint32_t kDefaultRatingsPerAddressDay = 25000;

class Store {
 public:
  struct Limits {
    uint64_t max_rides = 10000;
    uint64_t max_ride_bytes = 2ull * 1024 * 1024 * 1024;
    // Per address. One address can be a carrier-grade NAT with dozens of
    // players behind it, so each ceiling is 50 players' worth of the
    // per-owner limit below.
    uint32_t new_rides_per_address_day = kDefaultNewRidesPerAddressDay;
    uint32_t writes_per_address_day = kDefaultWritesPerAddressDay;
    uint32_t ratings_per_address_day = kDefaultRatingsPerAddressDay;  // ratings and purchases
    // Per owner (the token's key): what one player may do in a day.
    uint32_t new_rides_per_owner_day = kDefaultNewRidesPerOwnerDay;
    uint32_t writes_per_owner_day = kDefaultWritesPerOwnerDay;
    uint32_t ratings_per_owner_day = kDefaultRatingsPerOwnerDay;
    uint32_t quota_alert_percent = 85;
  };
  struct Usage {
    uint64_t rides = 0;
    uint64_t ride_bytes = 0;
    uint64_t max_rides = 10000;
    uint64_t max_ride_bytes = 2ull * 1024 * 1024 * 1024;
    uint32_t quota_alert_percent = 85;
    bool quota_alert = false;
  };

  explicit Store(std::filesystem::path dir);
  ~Store();

  // The leaderboards that decide the Online Tournament prizes (kRewards).
  void AttachBoards(lb::Store* boards);

  // Loads the index (or starts empty). False only when the directory cannot be
  // created or an existing index is unreadable.
  bool Open(std::string* error);

  void SetLimits(const Limits& limits);
  Limits limits() const;
  Usage usage();
  void SetClock(std::function<int64_t()> clock);

  // Immutable ban sets taken once from a BanSnapshot; values are unix
  // seconds until (0 = permanent). The store never takes a reloader lock.
  struct BanSets {
    const std::unordered_map<uint32_t, int64_t>* ride_bans = nullptr;
    const std::unordered_map<uint64_t, int64_t>* owner_bans = nullptr;
    uint64_t* lookup_probe = nullptr;  // optional test seam
  };

  Response Handle(const Request& req, std::string* log_line = nullptr,
                  const std::string& address = "",
                  BanSets bans = {nullptr, nullptr, nullptr}, int64_t now_unix = 0);

  // Decode, handle, encode: what both the server and the local client run.
  std::vector<uint8_t> HandleWire(const std::vector<uint8_t>& body,
                                  std::string* log_line = nullptr,
                                  const std::string& address = "",
                                  BanSets bans = {nullptr, nullptr, nullptr}, int64_t now_unix = 0);

  // Server-side owner token pin: check a leaderboard/library write token
  // against the owner's pin, creating a legacy trust-on-first-use pin when
  // the owner has no pin yet. Logs the outcome without the token.
  bool VerifyOwnerToken(uint64_t owner, const Token& token, bool legacy_row, std::string* log_line);
  // Read-only pin check for a write that has already passed validation and
  // caps: refuses a mismatch or corrupt pin, never writes a pin.
  bool CheckOwnerToken(uint64_t owner, const Token& token, bool legacy_row, std::string* log_line);
  // Commits a first-use pin after the protected write succeeded, outside the
  // leaderboard mutex; does not replace an existing pin.
  bool PinOwnerToken(uint64_t owner, const Token& token, bool legacy_row, std::string* log_line);

  // Loopback admin actions: archive/restore a ride record (ratings included)
  // and its files. False with a reason when the target is absent or refuses.
  bool AdminDeleteRide(uint32_t id, std::string* log = nullptr);
  bool AdminRestoreRide(uint32_t id, std::string* log = nullptr);
  bool AdminClearPin(uint64_t owner, std::string* log = nullptr);
  // Return the unkeyed token-key hex stored with a pin (for a key ban line).
  bool AdminPinKeyHex(uint64_t owner, std::string* key_hex, std::string* log = nullptr);

  size_t record_count();
  std::string Summary();
  // How many times the summary line and a ranking were computed rather than
  // served from the cache (for tests of the cache).
  uint64_t summary_builds();
  uint64_t rank_builds();
  bool SaveNow();
  const std::filesystem::path& dir() const { return dir_; }

 private:
  using Ratings = std::map<uint64_t, uint8_t>;  // rater owner key -> 1..10

  Record* FindById(uint32_t id);
  Record* FindByOwner(uint64_t owner);
  bool RideBannedLocked(const Record& r) const;
  std::vector<const Record*> Ranked(uint32_t min_ratings) const;
  void FillRanks(std::vector<Record>& out, uint32_t min_ratings);
  // The ranking for `min_ratings`, kept until the records, the ratings, the ban
  // sets or the clock the bans are read at change. Callers hold mutex_.
  struct RankedCache {
    std::vector<const Record*> list;
    std::unordered_map<uint32_t, uint32_t> rank_of;  // record id -> 1-based rank
  };
  const RankedCache& RankedCached(uint32_t min_ratings, RankedCache& scratch);
  // Every change to records_ or ratings_ calls this under mutex_.
  void Changed() { ++revision_; }
  void Recount(Record& r);

  bool WriteFile(uint32_t id, const std::vector<uint8_t>& data, bool is_photo);
  bool ReadFile(uint32_t id, std::vector<uint8_t>& data);
  void DeleteFiles(const Record& r);
  void ArchiveFiles(const Record& r);
  void PruneArchivedFiles();
  bool RemoveUnreferencedFiles(std::string* error);
  bool StoreFiles(const Request& req, Record& r, std::string* why);
  bool Save();
  bool Load(std::string* error);
  struct PinUpdate {
    bool needed = false;
    bool legacy = false;
    int64_t pinned_at = 0;
    std::array<uint8_t, 32> hash{};
    std::string key_hex;
  };
  struct WriteAccounting {
    std::string address;
    uint64_t owner = 0;
    int64_t day = 0;
    bool new_ride = false;
    bool count_write = false;
    bool count_rating = false;
  };
  int64_t NowSec() const;
  Response AddressLimitRefusal(const std::string& address, uint64_t owner, bool new_ride,
                               bool count_write, bool count_rating, int64_t day,
                               std::string& log);
  void PruneAddressDailyLocked(int64_t day);
  void CheckQuotaAlertLocked(std::string* log);
  uint64_t UsageBytesLocked() const;
  bool SaveNew(const Record& r, const PinUpdate& pin, const WriteAccounting& acct);
  bool SaveOverwrite(const Record& r, const PinUpdate& pin, const WriteAccounting& acct);
  bool SaveRating(const Record& r, uint64_t rater, uint8_t value, const PinUpdate& pin,
                  const WriteAccounting& acct);
  bool SaveUserData(const Record& r, const PinUpdate& pin, const WriteAccounting& acct);
#ifdef LARECOMP_RMR_SQLITE
  enum class PinCheck { kMatch, kMissing, kMismatch, kCorrupt };
  struct PinEntry {
    std::array<uint8_t, 32> hash{};
    std::string key_hex;
    bool legacy = false;
    bool corrupt = false;
  };
  static std::array<uint8_t, 32> TokenDigest(const Token& token);
  bool LoadPins(std::string* error);
  PinCheck CheckOwnerPin(uint64_t owner, const std::array<uint8_t, 32>& hash) const;
  bool InsertOwnerPin(larecomp::online::SqliteDb& db, uint64_t owner,
                      const std::array<uint8_t, 32>& hash, int64_t pinned_at,
                      bool legacy, const std::string& key_hex, std::string* error);
  bool SaveOwnerPin(uint64_t owner, const std::array<uint8_t, 32>& hash,
                    bool legacy, int64_t pinned_at, const std::string& key_hex,
                    std::string* error);
  bool BumpAddressCounters(larecomp::online::SqliteDb& db, const std::string& address,
                           uint64_t owner, int64_t day, bool new_ride, bool count_write, bool count_rating,
                           std::string* error);
  std::map<uint64_t, PinEntry> pins_;
  bool pin_table_corrupt_ = false;
#endif
  bool OpenSqlite(std::string* error, bool* imported);
  bool ParseLegacy(const std::filesystem::path& source,
                   std::vector<Record>& records,
                   std::map<uint32_t, Ratings>& ratings,
                   uint32_t& next_record, uint32_t& next_file,
                   std::string* error, bool* read_failed = nullptr) const;
  bool CreateSqliteFile(const std::filesystem::path& path, const std::vector<Record>& records,
                        const std::map<uint32_t, Ratings>& ratings, uint32_t next_record,
                        uint32_t next_file,
                        const std::map<std::string, std::string>& legacy_meta,
                        std::string* error);
  bool LoadSqlite(std::string* error);
  bool CheckLegacyUnchanged(std::string* error);
  bool RestoreOrphanedRecordFiles(std::string* error);

  Response Upload(const Request& req, uint64_t requester, std::string& log,
                  const std::string& address);
  Response Overwrite(const Request& req, uint64_t requester, Record& r, std::string& log,
                     const std::string& address);

  std::filesystem::path dir_;
  // Lock order: under rmr::Store::mutex_ the only other store lock taken is
  // lb::Store::mutex_ (tournament notes/rewards). The ban reloader mutex is
  // not taken under it: callers take a BanSnapshot before Handle and pass its
  // maps in. lb::Store::mutex_ must never call into rmr::Store while held; its
  // owner-token check runs read-only before it takes that lock, and its pin
  // write runs after the lock is released.
  std::mutex mutex_;
  std::vector<Record> records_;
  std::map<uint32_t, Ratings> ratings_;
  uint64_t revision_ = 0;
  uint64_t cache_revision_ = ~0ull;
  const void* cache_ride_bans_ = nullptr;
  const void* cache_owner_bans_ = nullptr;
  int64_t cache_now_ = 0;
  std::map<uint32_t, RankedCache> ranked_cache_;
  uint64_t summary_builds_ = 0;
  uint64_t rank_builds_ = 0;
  uint64_t summary_revision_ = ~0ull;
  std::string summary_cache_;
  uint32_t next_record_ = 1;
  uint32_t next_file_ = 1;
  uint64_t ride_bytes_ = 0;
  Limits limits_;
  std::function<int64_t()> clock_;
  bool quota_alert_latched_ = false;
  int64_t last_prune_day_ = -1;
  BanSets ban_sets_;
  int64_t ban_now_unix_ = 0;
  std::mt19937_64 rng_;
  tournament::Awards awards_;
  larecomp::online::SqliteDb* db_ = nullptr;
  std::string save_error_;
};

}  // namespace rmr
