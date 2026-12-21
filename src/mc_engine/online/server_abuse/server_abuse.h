#pragma once
//
// Shared abuse-protection core for the online servers.
//
// Pure, host-testable code with an injectable monotonic clock (milliseconds)
// and an injectable ban-file reader for tests:
//   - bounded token buckets by address, /24, key/owner and global scope, with
//     expiry and oldest-first eviction (never a global clear);
//   - a pressure state with hysteresis that shrinks discretionary classes;
//   - a canonical bans.txt parser, immutable snapshot and polling reloader
//     (last-good on bad file, legacy plain-IPv4 lines, through-path reads);
//   - a safe fixed-file writer for automatic-ban request spools;
//   - counters and a bounded-rate summary logger that masks addresses.
//

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace larecomp::online::abuse {

using Clock = std::function<int64_t()>;

int64_t SteadyNowMs();
Clock DefaultClock();
int64_t UnixNowMs();
Clock UnixClock();

// ------------------------------------------------------------ buckets -----

enum class BucketScope : uint8_t {
  kAddress = 0,
  kNetwork,
  kOwner,
  kKey,
  kGlobal,
  kCount
};

enum class BucketClass : uint8_t {
  kProvenGame = 0,
  kHealthAdmin,
  kControl,
  kDiscovery,
  kRead,
  kWrite,
  kUpload,
  kDownload,
  kRate,
  kCount
};

const char* BucketScopeName(BucketScope scope);
const char* BucketClassName(BucketClass cls);

struct BucketPolicy {
  // rate_per_sec <= 0 or burst <= 0 disables this class (unlimited).
  double rate_per_sec = 0.0;
  double burst = 0.0;
  bool discretionary = false;
  double busy_scale = 0.5;
  double critical_scale = 0.25;
};

struct PressureThresholds {
  double busy_enter = 0.75;
  double busy_leave = 0.50;
  double critical_enter = 0.90;
  double critical_leave = 0.70;
};

enum class PressureLevel : uint8_t { kNormal = 0, kBusy, kCritical };

const char* PressureLevelName(PressureLevel level);

struct LimiterOptions {
  size_t max_buckets = 4096;
  int64_t bucket_idle_ms = 300'000;
  PressureThresholds pressure{};
  std::array<BucketPolicy, static_cast<size_t>(BucketClass::kCount)> policies{};
  // Multiplies a class policy's rate and burst per scope (for example a /24
  // budget looser than one address). Defaults to 1 for every scope.
  std::array<double, static_cast<size_t>(BucketScope::kCount)> scope_scale{
      1.0, 1.0, 1.0, 1.0, 1.0};
};

struct LimiterStats {
  uint64_t allowed = 0;
  uint64_t denied = 0;
  uint64_t evictions = 0;
  uint64_t expired = 0;
  size_t buckets = 0;
  size_t peak_buckets = 0;
  std::array<uint64_t, static_cast<size_t>(BucketClass::kCount)> drops_by_class{};
};

struct BucketTarget {
  BucketScope scope = BucketScope::kAddress;
  uint64_t id = 0;
};

struct ConsumeResult {
  bool allowed = true;
  int64_t retry_after_ms = 0;
};

class PressureState {
 public:
  explicit PressureState(PressureThresholds thresholds = {});
  PressureLevel Observe(double load, int64_t now_ms);
  void Configure(PressureThresholds thresholds);
  PressureLevel level() const { return level_; }
  int64_t since_ms() const { return since_ms_; }
  uint64_t transitions() const { return transitions_; }

 private:
  PressureThresholds thresholds_;
  PressureLevel level_ = PressureLevel::kNormal;
  int64_t since_ms_ = 0;
  uint64_t transitions_ = 0;
};

class Limiter {
 public:
  explicit Limiter(LimiterOptions options = {}, Clock clock = {});
  Limiter(const Limiter&) = delete;
  Limiter& operator=(const Limiter&) = delete;

  void Configure(const LimiterOptions& options);
  LimiterOptions options() const;
  void SetClock(Clock clock);

  ConsumeResult Consume(BucketScope scope, BucketClass cls, uint64_t id,
                        double cost = 1.0);
  ConsumeResult Consume(std::initializer_list<BucketTarget> targets,
                        BucketClass cls, double cost = 1.0);

  PressureLevel ObservePressure(double load);
  PressureLevel pressure() const;
  int64_t pressure_since_ms() const;
  uint64_t pressure_transitions() const;

  LimiterStats stats() const;
  size_t bucket_count() const;
  std::string StatusJson() const;
  uint64_t DropCount(BucketClass cls) const;

 private:
  struct Key {
    BucketScope scope = BucketScope::kAddress;
    BucketClass cls = BucketClass::kRead;
    uint64_t id = 0;
    bool operator==(const Key&) const = default;
  };
  struct KeyHash {
    size_t operator()(const Key& k) const;
  };
  struct Bucket {
    double tokens = 0.0;
    int64_t last_ms = 0;
    int64_t last_used_ms = 0;
  };

  int64_t NowMs() const;
  double ScaleLocked(const BucketPolicy& policy) const;
  double ScopeFactorLocked(BucketScope scope) const;
  void SweepExpiredLocked(int64_t now_ms);
  Bucket& GetBucketLocked(const Key& key, const BucketPolicy& policy, int64_t now_ms);
  void RefillLocked(Bucket& bucket, const BucketPolicy& policy, int64_t now_ms,
                    double scale) const;

  mutable std::mutex mutex_;
  LimiterOptions options_;
  Clock clock_;
  PressureState pressure_;
  std::unordered_map<Key, Bucket, KeyHash> buckets_;
  LimiterStats stats_;
  int64_t last_sweep_ms_ = 0;
};

// ------------------------------------------------------------ bans --------

enum class BanKind : uint8_t {
  kIp = 0,
  kNet,
  kNic,
  kKey,
  kRide,
  kOwner,
  kMute
};

const char* BanKindName(BanKind kind);
bool ParseIpv4Host(const std::string& text, uint32_t* out_host);
std::string FormatIpv4Host(uint32_t host);
uint64_t Ipv4AddressKey(uint32_t host);
uint64_t Ipv4Net24Key(uint32_t host);

struct BanEntry {
  BanKind kind = BanKind::kIp;
  BanKind mute_kind = BanKind::kIp;  // only for kind == kMute
  std::string target;                 // normalized text as written in the list
  uint32_t ip = 0;                    // host order, for ip/net
  uint32_t network = 0;               // host order, masked, for net
  uint8_t prefix = 0;                 // 0..32, for net
  uint32_t ride = 0;                  // for ride
  uint64_t owner = 0;                 // for owner
  std::string key;                    // lowercase 64 hex, for key
  std::string nick;                   // normalized lowercase, for nick
  int64_t until = 0;                  // unix seconds; 0 = permanent
  std::string source;
  std::string reason;
  std::string id;
};

struct ParsedBanList {
  bool ok = false;
  std::vector<BanEntry> entries;
  size_t ignored_lines = 0;
  std::string error;
};

ParsedBanList ParseBanList(const std::string& text);
std::string FormatBanEntry(const BanEntry& entry);

class BanSnapshot {
 public:
  BanSnapshot() = default;
  explicit BanSnapshot(std::vector<BanEntry> entries);
  static std::shared_ptr<const BanSnapshot> Empty();

  bool IsBannedAddress(uint32_t ip_host, int64_t now_unix) const;
  bool IsBannedRide(uint32_t ride_id, int64_t now_unix) const;
  bool IsBannedOwner(uint64_t owner, int64_t now_unix) const;
  bool IsBannedKey(const std::string& key, int64_t now_unix) const;
  bool IsBannedNick(const std::string& nick, int64_t now_unix) const;
  bool IsMutedAddress(uint32_t ip_host, int64_t now_unix) const;
  bool IsMutedKey(const std::string& key, int64_t now_unix) const;
  bool IsMutedNick(const std::string& nick, int64_t now_unix) const;
  bool IsMutedOwner(uint64_t owner, int64_t now_unix) const;
  bool IsMutedRide(uint32_t ride_id, int64_t now_unix) const;
  size_t ActiveCount(int64_t now_unix) const;
  size_t size() const { return entries_.size(); }
  const std::vector<BanEntry>& entries() const { return entries_; }

 private:
  bool Active(const BanEntry& entry, int64_t now_unix) const;
  std::vector<BanEntry> entries_;
};

struct BanReadResult {
  bool ok = false;
  bool missing = false;
  std::string content;
  std::string error;
};

using BanFileReader = std::function<BanReadResult(const std::filesystem::path&)>;

struct BanReloaderOptions {
  int64_t interval_ms = 1000;
  size_t max_file_bytes = 256 * 1024;
};

enum class BanReloadResult : uint8_t {
  kNotDue = 0,
  kUnchanged,
  kLoaded,
  kError
};

struct BanReloaderStatus {
  uint64_t reloads = 0;
  uint64_t reload_errors = 0;
  uint64_t ignored_lines = 0;
  int64_t loaded_at_unix = 0;
  size_t active = 0;
  bool loaded = false;
  std::string last_error;
};

class BanListReloader {
 public:
  BanListReloader(std::filesystem::path path, Clock clock = {},
                  BanReloaderOptions options = {}, BanFileReader reader = {},
                  std::function<void(const std::string&)> logger = {});
  BanListReloader(const BanListReloader&) = delete;
  BanListReloader& operator=(const BanListReloader&) = delete;

  BanReloadResult ReloadNow();
  BanReloadResult MaybeReload();
  std::shared_ptr<const BanSnapshot> snapshot() const;
  BanReloaderStatus status() const;
  std::string StatusJson() const;
  // Clock the reloader uses (absolute milliseconds, converted to unix
  // seconds for ban `until` and status `reloaded_at`).
  int64_t NowUnixSeconds() const;
  const std::filesystem::path& path() const { return path_; }
  bool SetPath(std::filesystem::path path);

 private:
  BanReloadResult ReloadLocked(int64_t now_ms);
  void LogLocked(const std::string& line);

  std::filesystem::path path_;
  Clock clock_;
  BanReloaderOptions options_;
  BanFileReader reader_;
  std::function<void(const std::string&)> logger_;
  mutable std::mutex mutex_;
  std::shared_ptr<const BanSnapshot> snapshot_;
  int64_t last_attempt_ms_ = 0;
  bool attempted_ = false;
  std::string last_content_;
  std::string last_error_logged_;
  std::string last_warning_logged_;
  BanReloaderStatus status_;
};

// ------------------------------------------------------ request spool -----

// A service writes only its pre-created fixed regular spool file (opened with
// no-follow and checked as a regular file); it never creates, renames or
// deletes a path. Append refuses a line that would exceed the byte/line cap.
class RequestFileWriter {
 public:
  RequestFileWriter(std::filesystem::path path, size_t max_bytes = 64 * 1024,
                    size_t max_lines = 64);
  bool Append(const std::string& line);
  bool Clear();
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
  size_t max_bytes_;
  size_t max_lines_;
  std::mutex mutex_;
};

// ------------------------------------------------------ log and status ----

std::string MaskAddress(const std::string& address, bool full_addresses = false);
std::string SummaryLine(const std::string& action, const std::string& service,
                        const std::string& cls, const std::string& address,
                        uint64_t count, bool full_addresses = false);

class Counters {
 public:
  void Add(const std::string& name, uint64_t delta = 1);
  void Set(const std::string& name, uint64_t value);
  uint64_t Get(const std::string& name) const;
  std::map<std::string, uint64_t> Snapshot() const;
  std::string Json() const;

 private:
  mutable std::mutex mutex_;
  std::map<std::string, uint64_t> values_;
};

struct RateLimitedLogStats {
  uint64_t emitted = 0;
  uint64_t suppressed = 0;
  uint64_t evicted = 0;
  size_t keys = 0;
};

class RateLimitedLog {
 public:
  RateLimitedLog(size_t max_keys = 1024, int64_t interval_ms = 5000,
                 Clock clock = {});
  bool Allow(const std::string& key);
  RateLimitedLogStats stats() const;
  size_t size() const;

 private:
  struct Entry {
    int64_t last_ms = 0;
  };
  size_t max_keys_;
  int64_t interval_ms_;
  Clock clock_;
  mutable std::mutex mutex_;
  std::unordered_map<std::string, Entry> entries_;
  RateLimitedLogStats stats_;
};

}  // namespace larecomp::online::abuse
