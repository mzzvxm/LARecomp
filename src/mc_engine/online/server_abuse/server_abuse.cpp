#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif

#include "server_abuse.h"

#include "../log_address.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace larecomp::online::abuse {

namespace {

std::string JsonEscape(const std::string& text) {
  static const char* kHex = "0123456789abcdef";
  std::string out;
  for (const char ch : text) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c == '"') out += "\\\"";
    else if (c == '\\') out += "\\\\";
    else if (c == '\b') out += "\\b";
    else if (c == '\f') out += "\\f";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if (c == '\t') out += "\\t";
    else if (c < 0x20) {
      out += "\\u00";
      out += kHex[c >> 4];
      out += kHex[c & 15];
    } else {
      out += static_cast<char>(c);
    }
  }
  return out;
}

std::string JsonString(const std::string& text) { return "\"" + JsonEscape(text) + "\""; }

std::string FormatHex32(uint32_t v) {
  char b[16];
  std::snprintf(b, sizeof(b), "%08X", v);
  return b;
}

std::string FormatHex64(uint64_t v) {
  char b[24];
  std::snprintf(b, sizeof(b), "%016llX", static_cast<unsigned long long>(v));
  return b;
}

std::string Trim(const std::string& s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
  return s.substr(a, b - a);
}

std::string LowerAscii(std::string s) {
  for (char& c : s)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return s;
}

template <typename Map, typename K>
void MergeBanUntil(Map& map, const K& key, int64_t until) {
  const auto it = map.find(key);
  if (it == map.end()) {
    map.emplace(key, until);
  } else if (it->second == 0 || until == 0) {
    it->second = 0;
  } else if (until > it->second) {
    it->second = until;
  }
}

bool NormalizeNick(const std::string& in, std::string* out) {
  std::string s = Trim(in);
  if (s.empty() || s.size() > 64) return false;
  for (unsigned char c : s) {
    if (c < 0x20 || c == 0x7f) return false;
  }
  *out = LowerAscii(s);
  return true;
}

bool ParseHexExact(const std::string& text, size_t max_digits, uint64_t* out) {
  if (text.empty() || text.size() > max_digits) return false;
  uint64_t value = 0;
  for (char c : text) {
    unsigned digit = 0;
    if (c >= '0' && c <= '9') digit = static_cast<unsigned>(c - '0');
    else if (c >= 'a' && c <= 'f') digit = static_cast<unsigned>(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') digit = static_cast<unsigned>(c - 'A' + 10);
    else return false;
    value = (value << 4) | digit;
  }
  if (out) *out = value;
  return true;
}

bool ParseUint(const std::string& text, uint64_t* out) {
  if (text.empty() || text.size() > 20) return false;
  uint64_t value = 0;
  for (char c : text) {
    if (c < '0' || c > '9') return false;
    const uint64_t digit = static_cast<uint64_t>(c - '0');
    if (value > (std::numeric_limits<uint64_t>::max() - digit) / 10) return false;
    value = value * 10 + digit;
  }
  if (out) *out = value;
  return true;
}

// Split one line into whitespace-separated tokens, preserving quoted text and
// stopping at an unquoted '#'. Backslash escapes the next character.
bool TokenizeBanLine(const std::string& line, std::vector<std::string>* tokens) {
  tokens->clear();
  std::string current;
  bool in_token = false;
  bool in_quote = false;
  for (size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (c == '\0') return false;
    if (in_quote) {
      if (c == '\\' && i + 1 < line.size()) {
        const char n = line[++i];
        if (n == 'n') current.push_back('\n');
        else if (n == 't') current.push_back('\t');
        else current.push_back(n);
      } else if (c == '"') {
        in_quote = false;
      } else {
        current.push_back(c);
      }
      continue;
    }
    if (c == '"') {
      in_quote = true;
      in_token = true;
      continue;
    }
    if (c == '#') break;
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      if (in_token) {
        tokens->push_back(current);
        current.clear();
        in_token = false;
      }
      continue;
    }
    if (c == '\\' && i + 1 < line.size()) {
      current.push_back(line[++i]);
      in_token = true;
      continue;
    }
    current.push_back(c);
    in_token = true;
  }
  if (in_quote) return false;
  if (in_token) tokens->push_back(current);
  return true;
}

bool ParseBanKind(const std::string& text, BanKind* kind) {
  const std::string t = LowerAscii(text);
  if (t == "ip") *kind = BanKind::kIp;
  else if (t == "net") *kind = BanKind::kNet;
  else if (t == "nick") *kind = BanKind::kNic;
  else if (t == "key") *kind = BanKind::kKey;
  else if (t == "ride") *kind = BanKind::kRide;
  else if (t == "owner") *kind = BanKind::kOwner;
  else if (t == "mute") *kind = BanKind::kMute;
  else return false;
  return true;
}

bool ParseNetTarget(const std::string& text, BanEntry* entry) {
  const size_t slash = text.find('/');
  if (slash == std::string::npos) return false;
  const std::string address = text.substr(0, slash);
  const std::string prefix_text = text.substr(slash + 1);
  uint32_t ip = 0;
  uint64_t prefix = 0;
  if (!ParseIpv4Host(address, &ip) || !ParseUint(prefix_text, &prefix) || prefix > 32)
    return false;
  const uint32_t mask = prefix == 0 ? 0u : (prefix == 32 ? 0xFFFFFFFFu : ~0u << (32 - prefix));
  entry->network = ip & mask;
  entry->ip = entry->network;
  entry->prefix = static_cast<uint8_t>(prefix);
  entry->target = FormatIpv4Host(entry->network) + "/" + std::to_string(prefix);
  return true;
}

bool ParseBanTarget(BanKind kind, const std::string& raw, BanEntry* entry) {
  entry->kind = kind == BanKind::kMute ? BanKind::kMute : kind;
  const std::string text = Trim(raw);
  switch (kind) {
    case BanKind::kIp: {
      uint32_t ip = 0;
      if (!ParseIpv4Host(text, &ip)) return false;
      entry->ip = ip;
      entry->target = FormatIpv4Host(ip);
      return true;
    }
    case BanKind::kNet:
      return ParseNetTarget(text, entry);
    case BanKind::kNic: {
      std::string nick;
      if (!NormalizeNick(text, &nick)) return false;
      entry->nick = nick;
      entry->target = nick;
      return true;
    }
    case BanKind::kKey: {
      std::string key = LowerAscii(text);
      if (key.size() != 64 || !ParseHexExact(key, 64, nullptr)) return false;
      entry->key = key;
      entry->target = key;
      return true;
    }
    case BanKind::kRide: {
      std::string s = LowerAscii(text);
      if (s.rfind("0x", 0) == 0) s = s.substr(2);
      uint64_t value = 0;
      if (!ParseHexExact(s, 8, &value)) return false;
      entry->ride = static_cast<uint32_t>(value);
      entry->target = FormatHex32(entry->ride);
      return true;
    }
    case BanKind::kOwner: {
      std::string s = LowerAscii(text);
      if (s.rfind("0x", 0) == 0) s = s.substr(2);
      uint64_t value = 0;
      if (s.size() != 16 || !ParseHexExact(s, 16, &value)) return false;
      entry->owner = value;
      entry->target = FormatHex64(value);
      return true;
    }
    case BanKind::kMute:
      return false;
  }
  return false;
}

std::string QuoteBanValue(const std::string& value) {
  bool plain = !value.empty();
  for (unsigned char c : value) {
    if (c <= 0x20 || c >= 0x7f || c == '"' || c == '\\' || c == '=') {
      plain = false;
      break;
    }
  }
  if (plain) return value;
  std::string out = "\"";
  for (char c : value) {
    if (c == '"' || c == '\\') out.push_back('\\');
    out.push_back(c);
  }
  out.push_back('"');
  return out;
}

bool ParseFieldValue(const std::string& token, std::string* key, std::string* value,
                     bool* is_field) {
  const size_t eq = token.find('=');
  if (eq == std::string::npos) {
    *is_field = false;
    return true;
  }
  *key = LowerAscii(token.substr(0, eq));
  *value = token.substr(eq + 1);
  *is_field = true;
  return true;
}

bool ParseBanLine(const std::string& line, BanEntry* entry) {
  std::vector<std::string> tokens;
  if (!TokenizeBanLine(line, &tokens) || tokens.empty()) return false;
  BanKind kind = BanKind::kIp;
  if (!ParseBanKind(tokens[0], &kind)) return false;
  size_t index = 1;
  BanKind mute_kind = BanKind::kIp;
  std::string target;
  if (kind == BanKind::kMute) {
    if (tokens.size() < 3 || !ParseBanKind(tokens[1], &mute_kind) ||
        mute_kind == BanKind::kMute)
      return false;
    target = tokens[2];
    index = 3;
  } else {
    if (tokens.size() < 2) return false;
    target = tokens[1];
    index = 2;
  }
  if (!ParseBanTarget(kind == BanKind::kMute ? mute_kind : kind, target, entry)) return false;
  entry->kind = kind;
  entry->mute_kind = mute_kind;
  int positional = 0;
  for (; index < tokens.size(); ++index) {
    const std::string& token = tokens[index];
    std::string key, value;
    bool is_field = false;
    if (!ParseFieldValue(token, &key, &value, &is_field)) return false;
    if (!is_field) {
      if (positional == 0) key = "until";
      else if (positional == 1) key = "source";
      else if (positional == 2) key = "reason";
      else if (positional == 3) key = "id";
      else return false;
      value = token;
      ++positional;
    }
    if (key == "until") {
      uint64_t until = 0;
      if (!ParseUint(value, &until) || until > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
        return false;
      entry->until = static_cast<int64_t>(until);
    } else if (key == "source") {
      entry->source = value;
    } else if (key == "reason") {
      entry->reason = value;
    } else if (key == "id") {
      entry->id = value;
    } else {
      return false;
    }
  }
  return true;
}

std::string DefaultFieldJson(bool value) { return value ? "true" : "false"; }

}  // namespace

int64_t SteadyNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

Clock DefaultClock() {
  return [] { return SteadyNowMs(); };
}

int64_t UnixNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

Clock UnixClock() {
  return [] { return UnixNowMs(); };
}

const char* BucketScopeName(BucketScope scope) {
  switch (scope) {
    case BucketScope::kAddress: return "address";
    case BucketScope::kNetwork: return "net24";
    case BucketScope::kOwner: return "owner";
    case BucketScope::kKey: return "key";
    case BucketScope::kGlobal: return "global";
    case BucketScope::kCount: break;
  }
  return "?";
}

const char* BucketClassName(BucketClass cls) {
  switch (cls) {
    case BucketClass::kProvenGame: return "proven_game";
    case BucketClass::kHealthAdmin: return "health_admin";
    case BucketClass::kControl: return "control";
    case BucketClass::kDiscovery: return "discovery";
    case BucketClass::kRead: return "read";
    case BucketClass::kWrite: return "write";
    case BucketClass::kUpload: return "upload";
    case BucketClass::kDownload: return "download";
    case BucketClass::kRate: return "rate";
    case BucketClass::kLeaderboardWrite: return "leaderboard_write";
    case BucketClass::kCount: break;
  }
  return "?";
}

const char* PressureLevelName(PressureLevel level) {
  switch (level) {
    case PressureLevel::kNormal: return "normal";
    case PressureLevel::kBusy: return "busy";
    case PressureLevel::kCritical: return "critical";
  }
  return "?";
}

uint64_t Ipv4AddressKey(uint32_t host) { return host; }

uint64_t Ipv4Net24Key(uint32_t host) { return host & 0xFFFFFF00u; }

bool ParseIpv4Host(const std::string& text, uint32_t* out_host) {
  uint32_t value = 0;
  int parts = 0;
  size_t i = 0;
  while (i <= text.size()) {
    size_t j = i;
    uint32_t n = 0;
    while (j < text.size() && text[j] >= '0' && text[j] <= '9') {
      n = n * 10 + static_cast<uint32_t>(text[j] - '0');
      if (++j - i > 3) return false;
    }
    const size_t digits = j - i;
    if (digits == 0 || n > 255) return false;
    value = (value << 8) | n;
    ++parts;
    if (j == text.size()) break;
    if (text[j] != '.' || parts == 4) return false;
    i = j + 1;
  }
  if (parts != 4) return false;
  if (out_host) *out_host = value;
  return true;
}

std::string FormatIpv4Host(uint32_t host) {
  return std::to_string((host >> 24) & 255) + "." + std::to_string((host >> 16) & 255) +
         "." + std::to_string((host >> 8) & 255) + "." + std::to_string(host & 255);
}

// ------------------------------------------------------------ pressure ----

PressureState::PressureState(PressureThresholds thresholds) : thresholds_(thresholds) {}

void PressureState::Configure(PressureThresholds thresholds) {
  thresholds_ = thresholds;
}

PressureLevel PressureState::Observe(double load, int64_t now_ms) {
  if (load < 0) load = 0;
  PressureLevel next = level_;
  switch (level_) {
    case PressureLevel::kNormal:
      if (load >= thresholds_.critical_enter) next = PressureLevel::kCritical;
      else if (load >= thresholds_.busy_enter) next = PressureLevel::kBusy;
      break;
    case PressureLevel::kBusy:
      if (load >= thresholds_.critical_enter) next = PressureLevel::kCritical;
      else if (load <= thresholds_.busy_leave) next = PressureLevel::kNormal;
      break;
    case PressureLevel::kCritical:
      if (load <= thresholds_.busy_leave) next = PressureLevel::kNormal;
      else if (load <= thresholds_.critical_leave) next = PressureLevel::kBusy;
      break;
  }
  if (next != level_) {
    level_ = next;
    since_ms_ = now_ms;
    ++transitions_;
  }
  return level_;
}

// ------------------------------------------------------------ limiter -----

size_t Limiter::KeyHash::operator()(const Key& k) const {
  uint64_t h = 1469598103934665603ull;
  auto mix = [&](uint64_t v) {
    for (int i = 0; i < 8; ++i) {
      h ^= (v >> (i * 8)) & 0xffu;
      h *= 1099511628211ull;
    }
  };
  mix(static_cast<uint64_t>(k.scope));
  mix(static_cast<uint64_t>(k.cls));
  mix(k.id);
  return static_cast<size_t>(h);
}

Limiter::Limiter(LimiterOptions options, Clock clock)
    : options_(std::move(options)),
      clock_(clock ? std::move(clock) : DefaultClock()),
      pressure_(options_.pressure) {
  if (options_.max_buckets == 0) options_.max_buckets = 1;
}

void Limiter::Configure(const LimiterOptions& options) {
  std::lock_guard<std::mutex> lock(mutex_);
  options_ = options;
  if (options_.max_buckets == 0) options_.max_buckets = 1;
  pressure_.Configure(options_.pressure);
  while (buckets_.size() > options_.max_buckets) {
    buckets_.erase(lru_.front().key);
    lru_.pop_front();
    ++stats_.evictions;
  }
}

LimiterOptions Limiter::options() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return options_;
}

void Limiter::SetClock(Clock clock) {
  std::lock_guard<std::mutex> lock(mutex_);
  clock_ = clock ? std::move(clock) : DefaultClock();
}

int64_t Limiter::NowMs() const { return clock_ ? clock_() : SteadyNowMs(); }

double Limiter::ScaleLocked(const BucketPolicy& policy) const {
  if (!policy.discretionary) return 1.0;
  switch (pressure_.level()) {
    case PressureLevel::kBusy:
      return std::clamp(policy.busy_scale, 0.0, 1.0);
    case PressureLevel::kCritical:
      return std::clamp(policy.critical_scale, 0.0, 1.0);
    case PressureLevel::kNormal:
      break;
  }
  return 1.0;
}

double Limiter::ScopeFactorLocked(BucketScope scope) const {
  const size_t index = static_cast<size_t>(scope);
  if (index >= options_.scope_scale.size()) return 1.0;
  return std::max(0.0, options_.scope_scale[index]);
}

void Limiter::MaybeSweepLocked(int64_t now_ms) {
  if (!has_swept_) {
    has_swept_ = true;
    last_sweep_ms_ = now_ms;
    return;
  }
  const int64_t interval = std::max<int64_t>(0, options_.sweep_interval_ms);
  if (now_ms >= last_sweep_ms_ && now_ms - last_sweep_ms_ < interval) return;
  // The LRU list is ordered by last use, so expired buckets are at the front.
  while (!lru_.empty() && now_ms >= lru_.front().last_used_ms &&
         now_ms - lru_.front().last_used_ms >= options_.bucket_idle_ms) {
    buckets_.erase(lru_.front().key);
    lru_.pop_front();
    ++stats_.expired;
  }
  ++sweeps_;
  last_sweep_ms_ = now_ms;
}

Limiter::BucketList::iterator Limiter::FindBucketLocked(const Key& key) {
  const auto it = buckets_.find(key);
  return it == buckets_.end() ? lru_.end() : it->second;
}

void Limiter::TouchLocked(BucketList::iterator it) {
  if (it != lru_.end()) lru_.splice(lru_.end(), lru_, it);
}

Limiter::BucketList::iterator Limiter::CreateBucketLocked(
    const Key& key, const BucketPolicy& policy, int64_t now_ms,
    const std::vector<Key>& protected_keys) {
  if (buckets_.size() >= options_.max_buckets) {
    auto victim = lru_.end();
    for (auto it = lru_.begin(); it != lru_.end(); ++it) {
      if (std::find(protected_keys.begin(), protected_keys.end(), it->key) ==
          protected_keys.end()) {
        victim = it;
        break;
      }
    }
    if (victim == lru_.end()) return lru_.end();
    buckets_.erase(victim->key);
    lru_.erase(victim);
    ++stats_.evictions;
  }
  const double scale = ScaleLocked(policy) * ScopeFactorLocked(key.scope);
  Bucket bucket;
  bucket.key = key;
  bucket.tokens = std::max(0.0, policy.burst * scale);
  bucket.last_ms = now_ms;
  bucket.last_used_ms = now_ms;
  lru_.push_back(bucket);
  auto it = std::prev(lru_.end());
  buckets_.emplace(key, it);
  stats_.peak_buckets = std::max(stats_.peak_buckets, buckets_.size());
  return it;
}

void Limiter::RefillLocked(Bucket& bucket, const BucketPolicy& policy, int64_t now_ms,
                           double scale) const {
  const double capacity = std::max(0.0, policy.burst * scale);
  const double rate = std::max(0.0, policy.rate_per_sec * scale);
  const int64_t elapsed = std::max<int64_t>(0, now_ms - bucket.last_ms);
  if (elapsed > 0) {
    bucket.tokens = std::min(capacity, bucket.tokens + elapsed * rate / 1000.0);
    bucket.last_ms = now_ms;
  }
  if (bucket.tokens > capacity) bucket.tokens = capacity;
}

ConsumeResult Limiter::Consume(BucketScope scope, BucketClass cls, uint64_t id,
                               double cost) {
  return Consume({{scope, id}}, cls, cost);
}

ConsumeResult Limiter::Consume(std::initializer_list<BucketTarget> targets, BucketClass cls,
                               double cost) {
  std::lock_guard<std::mutex> lock(mutex_);
  ConsumeResult result;
  const size_t ci = static_cast<size_t>(cls);
  if (ci >= options_.policies.size()) {
    ++stats_.allowed;
    return result;
  }
  const BucketPolicy& policy = options_.policies[ci];
  if (cost <= 0.0) cost = 1.0;
  const int64_t now_ms = NowMs();
  MaybeSweepLocked(now_ms);
  std::vector<Key> keys, address_keys, other_keys;
  keys.reserve(targets.size());
  for (const auto& target : targets) {
    if (static_cast<size_t>(target.scope) >= static_cast<size_t>(BucketScope::kCount)) continue;
    const Key key{target.scope, cls, target.id};
    if (std::find(keys.begin(), keys.end(), key) != keys.end()) continue;
    keys.push_back(key);
    if (target.scope == BucketScope::kAddress) address_keys.push_back(key);
    else other_keys.push_back(key);
  }
  if (keys.empty()) {
    ++stats_.allowed;
    ++allowed_by_class_[ci];
    return result;
  }
  if (keys.size() > options_.max_buckets) {
    ++stats_.denied;
    ++stats_.drops_by_class[ci];
    result.allowed = false;
    result.retry_after_ms = 1;
    return result;
  }
  auto record_address = [&](const Bucket& bucket) {
    if (bucket.key.scope != BucketScope::kAddress) return;
    if (bucket.allowed_address <= busiest_count_[ci]) return;
    busiest_count_[ci] = bucket.allowed_address;
    busiest_address_[ci] = static_cast<uint32_t>(bucket.key.id);
  };
  if (policy.rate_per_sec <= 0.0 || policy.burst <= 0.0) {
    // Class disabled/unlimited: still count traffic for the status report,
    // but only address buckets are created for the busiest-address view.
    for (const Key& key : address_keys) {
      auto it = FindBucketLocked(key);
      if (it == lru_.end())
        it = CreateBucketLocked(key, policy, now_ms, keys);
      if (it == lru_.end()) continue;
      it->last_used_ms = now_ms;
      ++it->allowed_address;
      TouchLocked(it);
      record_address(*it);
    }
    ++stats_.allowed;
    ++allowed_by_class_[ci];
    return result;
  }
  auto deny_result = [&](int64_t retry_ms) {
    ++stats_.denied;
    ++stats_.drops_by_class[ci];
    result.allowed = false;
    result.retry_after_ms = retry_ms;
    return result;
  };
  auto retry_for = [&](const Bucket& bucket, double scale) {
    const double deficit = std::max(0.0, cost - bucket.tokens);
    const double rate = std::max(0.0, policy.rate_per_sec * scale);
    int64_t wait = rate > 0.0 ? static_cast<int64_t>(std::ceil(deficit * 1000.0 / rate)) : 0;
    if (wait < 1 && rate > 0.0) wait = 1;
    return wait;
  };
  std::vector<BucketList::iterator> checked;
  checked.reserve(keys.size());
  bool denied = false;
  int64_t retry_ms = 0;
  // Check existing address buckets (creating the address bucket if needed)
  // before any /24 or owner/key/global bucket is created.
  for (const Key& key : address_keys) {
    auto it = FindBucketLocked(key);
    if (it == lru_.end()) it = CreateBucketLocked(key, policy, now_ms, keys);
    if (it == lru_.end()) {
      denied = true;
      retry_ms = std::max<int64_t>(retry_ms, 1);
      continue;
    }
    const double scale = ScaleLocked(policy) * ScopeFactorLocked(key.scope);
    RefillLocked(*it, policy, now_ms, scale);
    it->last_used_ms = now_ms;
    TouchLocked(it);
    checked.push_back(it);
    if (it->tokens + 1e-9 < cost) {
      denied = true;
      retry_ms = std::max(retry_ms, retry_for(*it, scale));
    }
  }
  if (denied) return deny_result(retry_ms);
  // Existing non-address buckets: check before creating any missing ones.
  std::vector<Key> missing;
  for (const Key& key : other_keys) {
    auto it = FindBucketLocked(key);
    if (it == lru_.end()) {
      missing.push_back(key);
      continue;
    }
    const double scale = ScaleLocked(policy) * ScopeFactorLocked(key.scope);
    RefillLocked(*it, policy, now_ms, scale);
    it->last_used_ms = now_ms;
    TouchLocked(it);
    checked.push_back(it);
    if (it->tokens + 1e-9 < cost) {
      denied = true;
      retry_ms = std::max(retry_ms, retry_for(*it, scale));
    }
  }
  if (denied) return deny_result(retry_ms);
  for (const Key& key : missing) {
    auto it = CreateBucketLocked(key, policy, now_ms, keys);
    if (it == lru_.end()) {
      denied = true;
      retry_ms = std::max<int64_t>(retry_ms, 1);
      continue;
    }
    const double scale = ScaleLocked(policy) * ScopeFactorLocked(key.scope);
    it->last_used_ms = now_ms;
    checked.push_back(it);
    if (it->tokens + 1e-9 < cost) {
      denied = true;
      retry_ms = std::max(retry_ms, retry_for(*it, scale));
    }
  }
  if (denied) return deny_result(retry_ms);
  for (auto it : checked) {
    it->tokens -= cost;
    if (it->key.scope == BucketScope::kAddress) {
      ++it->allowed_address;
      record_address(*it);
    }
  }
  ++stats_.allowed;
  ++allowed_by_class_[ci];
  return result;
}

PressureLevel Limiter::ObservePressure(double load) {
  std::lock_guard<std::mutex> lock(mutex_);
  return pressure_.Observe(load, NowMs());
}

PressureLevel Limiter::pressure() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return pressure_.level();
}

int64_t Limiter::pressure_since_ms() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return pressure_.since_ms();
}

uint64_t Limiter::pressure_transitions() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return pressure_.transitions();
}

LimiterStats Limiter::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  LimiterStats out = stats_;
  out.buckets = buckets_.size();
  out.allowed_by_class = allowed_by_class_;
  out.sweeps = sweeps_;
  return out;
}

size_t Limiter::bucket_count() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return buckets_.size();
}

uint64_t Limiter::DropCount(BucketClass cls) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const size_t ci = static_cast<size_t>(cls);
  return ci < stats_.drops_by_class.size() ? stats_.drops_by_class[ci] : 0;
}

uint64_t Limiter::AllowedCount(BucketClass cls) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const size_t ci = static_cast<size_t>(cls);
  return ci < allowed_by_class_.size() ? allowed_by_class_[ci] : 0;
}

std::string Limiter::StatusJson() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::string json = "{\"rate_drops\":{";
  for (size_t i = 0; i < stats_.drops_by_class.size(); ++i) {
    if (i) json += ",";
    json += JsonString(BucketClassName(static_cast<BucketClass>(i))) + ":" +
            std::to_string(stats_.drops_by_class[i]);
  }
  json += "},\"allowed\":{";
  for (size_t i = 0; i < allowed_by_class_.size(); ++i) {
    if (i) json += ",";
    json += JsonString(BucketClassName(static_cast<BucketClass>(i))) + ":" +
            std::to_string(allowed_by_class_[i]);
  }
  json += "},\"busiest_addresses\":{";
  for (size_t i = 0; i < busiest_count_.size(); ++i) {
    if (i) json += ",";
    const std::string address = busiest_count_[i] == 0
        ? std::string()
        : MaskAddress(FormatIpv4Host(busiest_address_[i]));
    json += JsonString(BucketClassName(static_cast<BucketClass>(i))) + ":{\"address\":" +
            JsonString(address) + ",\"count\":" + std::to_string(busiest_count_[i]) + "}";
  }
  json += "},\"pressure\":{\"level\":" +
          JsonString(PressureLevelName(pressure_.level())) +
          ",\"since_ms\":" + std::to_string(pressure_.since_ms()) +
          ",\"transitions\":" + std::to_string(pressure_.transitions()) +
          "},\"buckets\":{\"size\":" + std::to_string(buckets_.size()) +
          ",\"max\":" + std::to_string(options_.max_buckets) +
          ",\"peak\":" + std::to_string(stats_.peak_buckets) +
          ",\"evictions\":" + std::to_string(stats_.evictions) +
          ",\"expired\":" + std::to_string(stats_.expired) +
          ",\"sweeps\":" + std::to_string(sweeps_) +
          ",\"allowed\":" + std::to_string(stats_.allowed) +
          ",\"denied\":" + std::to_string(stats_.denied) + "}}";
  return json;
}

// ------------------------------------------------------------ bans --------

const char* BanKindName(BanKind kind) {
  switch (kind) {
    case BanKind::kIp: return "ip";
    case BanKind::kNet: return "net";
    case BanKind::kNic: return "nick";
    case BanKind::kKey: return "key";
    case BanKind::kRide: return "ride";
    case BanKind::kOwner: return "owner";
    case BanKind::kMute: return "mute";
  }
  return "?";
}

ParsedBanList ParseBanList(const std::string& text) {
  ParsedBanList out;
  if (text.find('\0') != std::string::npos) {
    out.error = "ban file contains NUL";
    return out;
  }
  bool first_content = true;
  size_t pos = 0;
  while (pos <= text.size()) {
    const size_t nl = text.find('\n', pos);
    std::string line = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const std::string trimmed = Trim(line);
    if (!trimmed.empty()) {
      if (trimmed[0] == '#') {
        std::string body = Trim(trimmed.substr(1));
        if (body.rfind("larecomp-bans-v", 0) == 0) {
          if (body != "larecomp-bans-v1") {
            out.error = "unsupported ban list version: " + body;
            return out;
          }
          first_content = false;
          if (nl == std::string::npos) break;
          pos = nl + 1;
          continue;
        }
      } else if (first_content && trimmed.rfind("larecomp-bans-v", 0) == 0) {
        if (trimmed != "larecomp-bans-v1") {
          out.error = "unsupported ban list version: " + trimmed;
          return out;
        }
        first_content = false;
        if (nl == std::string::npos) break;
        pos = nl + 1;
        continue;
      } else if (trimmed.rfind("larecomp-bans-v", 0) == 0) {
        out.error = "unsupported ban list version: " + trimmed;
        return out;
      }
      if (trimmed[0] != '#') {
        first_content = false;
        BanEntry entry;
        std::vector<std::string> tokens;
        if (!TokenizeBanLine(trimmed, &tokens)) {
          ++out.ignored_lines;
        } else if (tokens.size() == 1 && tokens[0].find('=') == std::string::npos) {
          uint32_t ip = 0;
          if (ParseIpv4Host(tokens[0], &ip)) {
            entry.kind = BanKind::kIp;
            entry.ip = ip;
            entry.target = FormatIpv4Host(ip);
            entry.source = "legacy";
            out.entries.push_back(std::move(entry));
          } else {
            ++out.ignored_lines;
          }
        } else if (ParseBanLine(trimmed, &entry)) {
          out.entries.push_back(std::move(entry));
        } else {
          ++out.ignored_lines;
        }
      }
    }
    if (nl == std::string::npos) break;
    pos = nl + 1;
  }
  out.ok = true;
  return out;
}

std::string FormatBanEntry(const BanEntry& entry) {
  std::string out = BanKindName(entry.kind);
  if (entry.kind == BanKind::kMute) {
    out += " " + std::string(BanKindName(entry.mute_kind));
  }
  out += " " + QuoteBanValue(entry.target);
  out += " until=" + std::to_string(entry.until);
  out += " source=" + QuoteBanValue(entry.source);
  out += " reason=" + QuoteBanValue(entry.reason);
  out += " id=" + QuoteBanValue(entry.id);
  return out;
}

BanSnapshot::BanSnapshot(std::vector<BanEntry> entries) : entries_(std::move(entries)) {
  for (const BanEntry& e : entries_) {
    switch (e.kind) {
      case BanKind::kIp:
        MergeBanUntil(ip_bans_, e.ip, e.until);
        break;
      case BanKind::kNet: {
        const uint32_t mask =
            e.prefix == 0 ? 0u : (e.prefix == 32 ? 0xFFFFFFFFu : ~0u << (32 - e.prefix));
        MergeBanUntil(net_bans_[e.prefix], e.network & mask, e.until);
        break;
      }
      case BanKind::kNic:
        MergeBanUntil(nick_bans_, e.nick, e.until);
        break;
      case BanKind::kKey:
        MergeBanUntil(key_bans_, e.key, e.until);
        break;
      case BanKind::kRide:
        MergeBanUntil(ride_bans_, e.ride, e.until);
        break;
      case BanKind::kOwner:
        MergeBanUntil(owner_bans_, e.owner, e.until);
        break;
      case BanKind::kMute:
        break;
    }
  }
}

std::shared_ptr<const BanSnapshot> BanSnapshot::Empty() {
  static const auto empty = std::make_shared<const BanSnapshot>();
  return empty;
}

bool BanSnapshot::Active(const BanEntry& entry, int64_t now_unix) const {
  return entry.until == 0 || entry.until > now_unix;
}

bool BanSnapshot::IsBannedAddress(uint32_t ip_host, int64_t now_unix) const {
#ifdef LARECOMP_SQLITE_TEST
  lookup_probe_.fetch_add(1, std::memory_order_relaxed);
#endif
  const auto ip = ip_bans_.find(ip_host);
  if (ip != ip_bans_.end() && (ip->second == 0 || ip->second > now_unix)) return true;
  for (size_t prefix = 0; prefix <= 32; ++prefix) {
    const uint32_t mask =
        prefix == 0 ? 0u : (prefix == 32 ? 0xFFFFFFFFu : ~0u << (32 - prefix));
    const auto it = net_bans_[prefix].find(ip_host & mask);
    if (it != net_bans_[prefix].end() && (it->second == 0 || it->second > now_unix)) return true;
  }
  return false;
}

bool BanSnapshot::IsBannedRide(uint32_t ride_id, int64_t now_unix) const {
#ifdef LARECOMP_SQLITE_TEST
  lookup_probe_.fetch_add(1, std::memory_order_relaxed);
#endif
  const auto it = ride_bans_.find(ride_id);
  return it != ride_bans_.end() && (it->second == 0 || it->second > now_unix);
}

bool BanSnapshot::IsBannedOwner(uint64_t owner, int64_t now_unix) const {
#ifdef LARECOMP_SQLITE_TEST
  lookup_probe_.fetch_add(1, std::memory_order_relaxed);
#endif
  const auto it = owner_bans_.find(owner);
  return it != owner_bans_.end() && (it->second == 0 || it->second > now_unix);
}

bool BanSnapshot::IsBannedKey(const std::string& key, int64_t now_unix) const {
#ifdef LARECOMP_SQLITE_TEST
  lookup_probe_.fetch_add(1, std::memory_order_relaxed);
#endif
  const std::string wanted = LowerAscii(key);
  const auto it = key_bans_.find(wanted);
  return it != key_bans_.end() && (it->second == 0 || it->second > now_unix);
}

bool BanSnapshot::IsBannedNick(const std::string& nick, int64_t now_unix) const {
#ifdef LARECOMP_SQLITE_TEST
  lookup_probe_.fetch_add(1, std::memory_order_relaxed);
#endif
  std::string wanted;
  if (!NormalizeNick(nick, &wanted)) return false;
  const auto it = nick_bans_.find(wanted);
  return it != nick_bans_.end() && (it->second == 0 || it->second > now_unix);
}

#ifdef LARECOMP_SQLITE_TEST
void BanSnapshot::ResetLookupProbeForTest() const {
  lookup_probe_.store(0, std::memory_order_relaxed);
}

uint64_t BanSnapshot::LookupProbeForTest() const {
  return lookup_probe_.load(std::memory_order_relaxed);
}
#endif

bool BanSnapshot::IsMutedAddress(uint32_t ip_host, int64_t now_unix) const {
  for (const BanEntry& e : entries_) {
    if (e.kind != BanKind::kMute || !Active(e, now_unix)) continue;
    if (e.mute_kind == BanKind::kIp && e.ip == ip_host) return true;
    if (e.mute_kind == BanKind::kNet) {
      const uint32_t mask = e.prefix == 0 ? 0u : (e.prefix == 32 ? 0xFFFFFFFFu : ~0u << (32 - e.prefix));
      if ((ip_host & mask) == (e.network & mask)) return true;
    }
  }
  return false;
}

bool BanSnapshot::IsMutedKey(const std::string& key, int64_t now_unix) const {
  const std::string wanted = LowerAscii(key);
  for (const BanEntry& e : entries_)
    if (e.kind == BanKind::kMute && e.mute_kind == BanKind::kKey && Active(e, now_unix) &&
        e.key == wanted) return true;
  return false;
}

bool BanSnapshot::IsMutedNick(const std::string& nick, int64_t now_unix) const {
  std::string wanted;
  if (!NormalizeNick(nick, &wanted)) return false;
  for (const BanEntry& e : entries_)
    if (e.kind == BanKind::kMute && e.mute_kind == BanKind::kNic && Active(e, now_unix) &&
        e.nick == wanted) return true;
  return false;
}

bool BanSnapshot::IsMutedOwner(uint64_t owner, int64_t now_unix) const {
  for (const BanEntry& e : entries_)
    if (e.kind == BanKind::kMute && e.mute_kind == BanKind::kOwner && Active(e, now_unix) &&
        e.owner == owner) return true;
  return false;
}

bool BanSnapshot::IsMutedRide(uint32_t ride_id, int64_t now_unix) const {
  for (const BanEntry& e : entries_)
    if (e.kind == BanKind::kMute && e.mute_kind == BanKind::kRide && Active(e, now_unix) &&
        e.ride == ride_id) return true;
  return false;
}

size_t BanSnapshot::ActiveCount(int64_t now_unix) const {
  size_t count = 0;
  for (const BanEntry& e : entries_)
    if (Active(e, now_unix)) ++count;
  return count;
}

namespace {

BanReadResult ReadBanFileDefault(const std::filesystem::path& path, size_t max_bytes) {
  BanReadResult out;
  if (path.empty()) {
    out.ok = true;
    out.missing = true;
    return out;
  }
  std::error_code ec;
  const auto status = std::filesystem::symlink_status(path, ec);
  if (ec) {
    if (ec == std::errc::no_such_file_or_directory) {
      out.ok = true;
      out.missing = true;
      return out;
    }
    out.error = ec.message();
    return out;
  }
  if (!std::filesystem::exists(status)) {
    out.ok = true;
    out.missing = true;
    return out;
  }
  if (std::filesystem::is_symlink(status) || !std::filesystem::is_regular_file(status)) {
    out.error = "not a regular file";
    return out;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    out.error = "cannot open file";
    return out;
  }
  std::error_code size_ec;
  const auto size = std::filesystem::file_size(path, size_ec);
  if (!size_ec && size > max_bytes) {
    out.error = "file too large";
    return out;
  }
  std::string content;
  if (!size_ec) content.reserve(static_cast<size_t>(size));
  char chunk[8192];
  while (in) {
    in.read(chunk, sizeof(chunk));
    const auto got = in.gcount();
    if (got <= 0) break;
    if (content.size() + static_cast<size_t>(got) > max_bytes) {
      out.error = "file too large";
      return out;
    }
    content.append(chunk, static_cast<size_t>(got));
  }
  if (in.bad()) {
    out.error = "cannot read file";
    return out;
  }
  out.ok = true;
  out.content = std::move(content);
  return out;
}

}  // namespace

BanListReloader::BanListReloader(std::filesystem::path path, Clock clock,
                                 BanReloaderOptions options, BanFileReader reader,
                                 std::function<void(const std::string&)> logger)
    : path_(std::move(path)),
      clock_(clock ? std::move(clock) : UnixClock()),
      options_(options),
      reader_(std::move(reader)),
      logger_(std::move(logger)),
      snapshot_(BanSnapshot::Empty()) {
  if (options_.interval_ms < 0) options_.interval_ms = 0;
  if (options_.max_file_bytes == 0) options_.max_file_bytes = 1;
}

BanReloadResult BanListReloader::ReloadImpl(bool only_if_due) {
  int64_t now_ms = 0;
  std::filesystem::path path;
  BanReloaderOptions options;
  BanFileReader reader;
  std::function<void(const std::string&)> logger;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    now_ms = clock_ ? clock_() : UnixNowMs();
    if (only_if_due && attempted_ && now_ms >= last_attempt_ms_ &&
        now_ms - last_attempt_ms_ < options_.interval_ms)
      return BanReloadResult::kNotDue;
    last_attempt_ms_ = now_ms;
    attempted_ = true;
    path = path_;
    options = options_;
    reader = reader_;
    logger = logger_;
  }
  BanReadResult read = reader ? reader(path) : ReadBanFileDefault(path, options.max_file_bytes);
  std::string content;
  ParsedBanList parsed;
  if (read.ok) {
    content = read.missing ? std::string() : read.content;
    if (content.size() > options.max_file_bytes) {
      read.ok = false;
      read.error = "file too large";
    } else {
      parsed = ParseBanList(content);
      if (!parsed.ok) {
        read.ok = false;
        read.error = parsed.error;
      }
    }
  }
  std::vector<std::string> logs;
  BanReloadResult result = BanReloadResult::kError;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto fail = [&](const std::string& why) {
      ++status_.reload_errors;
      status_.last_error = why.empty() ? "cannot load ban file" : why;
      if (last_error_logged_ != status_.last_error) {
        logs.push_back("bans: cannot load " + path_.string() + ": " + status_.last_error +
                       " (keeping last good)");
        last_error_logged_ = status_.last_error;
      }
      return BanReloadResult::kError;
    };
    if (!read.ok) {
      result = fail(read.error);
    } else {
      const bool last_good_nonempty = snapshot_ && !snapshot_->entries().empty();
      if (read.missing && last_good_nonempty) {
        result = fail("ban file missing");
      } else if (parsed.entries.empty() && parsed.ignored_lines > 0 && last_good_nonempty) {
        result = fail("ban file has no valid entries");
      } else {
        status_.last_error.clear();
        last_error_logged_.clear();
        status_.ignored_lines = parsed.ignored_lines;
        status_.loaded = true;
        status_.loaded_at_unix = now_ms / 1000;
        ++status_.reloads;
        const bool changed = last_content_ != content || status_.reloads == 1;
        if (changed) {
          last_content_ = content;
          snapshot_ = std::make_shared<const BanSnapshot>(std::move(parsed.entries));
          if (!path_.empty()) {
            logs.push_back("bans: loaded " + std::to_string(snapshot_->size()) +
                           " active or expired " +
                           (snapshot_->size() == 1 ? "entry" : "entries") + " from " +
                           path_.string());
          }
        }
        if (parsed.ignored_lines > 0 && !path_.empty()) {
          const std::string warning = "bans: " + std::to_string(parsed.ignored_lines) +
                                      " malformed line(s) ignored in " + path_.string();
          if (last_warning_logged_ != warning) {
            logs.push_back(warning);
            last_warning_logged_ = warning;
          }
        } else if (!path_.empty()) {
          last_warning_logged_.clear();
        }
        result = changed ? BanReloadResult::kLoaded : BanReloadResult::kUnchanged;
      }
    }
  }
  for (const auto& line : logs)
    if (logger) logger(line);
  return result;
}

BanReloadResult BanListReloader::ReloadNow() {
  return ReloadImpl(false);
}

BanReloadResult BanListReloader::MaybeReload() {
  return ReloadImpl(true);
}

std::shared_ptr<const BanSnapshot> BanListReloader::snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return snapshot_ ? snapshot_ : BanSnapshot::Empty();
}

BanReloaderStatus BanListReloader::status() const {
  std::lock_guard<std::mutex> lock(mutex_);
  BanReloaderStatus out = status_;
  const int64_t now_ms = clock_ ? clock_() : UnixNowMs();
  out.active = snapshot_ ? snapshot_->ActiveCount(now_ms / 1000) : 0;
  return out;
}

std::string BanListReloader::StatusJson() const {
  const BanReloaderStatus s = status();
  return "{\"active\":" + std::to_string(s.active) +
         ",\"ignored_lines\":" + std::to_string(s.ignored_lines) +
         ",\"last_error\":" + JsonString(s.last_error) +
         ",\"loaded\":" + DefaultFieldJson(s.loaded) +
         ",\"reload_errors\":" + std::to_string(s.reload_errors) +
         ",\"reloads\":" + std::to_string(s.reloads) +
         ",\"reloaded_at\":" + std::to_string(s.loaded_at_unix) + "}";
}

int64_t BanListReloader::NowUnixSeconds() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return (clock_ ? clock_() : UnixNowMs()) / 1000;
}

bool BanListReloader::SetPath(std::filesystem::path path) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (path == path_) return false;
  path_ = std::move(path);
  attempted_ = false;
  last_attempt_ms_ = 0;
  last_content_.clear();
  last_error_logged_.clear();
  last_warning_logged_.clear();
  return true;
}

// ------------------------------------------------------ request spool -----

namespace {

#ifdef _WIN32
bool SpoolHandleAllowed(HANDLE h) {
  FILE_ATTRIBUTE_TAG_INFO tag{};
  if (!GetFileInformationByHandleEx(h, FileAttributeTagInfo, &tag, sizeof(tag)) ||
      (tag.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)))
    return false;
  BY_HANDLE_FILE_INFORMATION info{};
  return GetFileInformationByHandle(h, &info) && info.nNumberOfLinks == 1;
}
#else
bool SpoolStatAllowed(const struct stat& st, int64_t expected_uid) {
  const uid_t wanted =
      expected_uid >= 0 ? static_cast<uid_t>(expected_uid) : static_cast<uid_t>(geteuid());
  return S_ISREG(st.st_mode) && st.st_uid == wanted && st.st_nlink == 1;
}
#endif

void SyncSpoolFile(const std::filesystem::path& path, int64_t expected_uid) {
  (void)expected_uid;
#ifdef LARECOMP_SQLITE_TEST
  if (auto& hook = RequestFileWriterTestFsyncHook()) {
    const std::function<void()> copy = hook;
    if (copy) copy();
  }
#endif
#ifdef _WIN32
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (h == INVALID_HANDLE_VALUE) return;
  if (SpoolHandleAllowed(h)) FlushFileBuffers(h);
  CloseHandle(h);
#else
  const int fd = open(path.c_str(), O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) return;
  struct stat st{};
  if (fstat(fd, &st) == 0 && SpoolStatAllowed(st, expected_uid)) fsync(fd);
  close(fd);
#endif
}

}  // namespace

#ifdef LARECOMP_SQLITE_TEST
std::function<void()>& RequestFileWriterTestFsyncHook() {
  static std::function<void()> hook;
  return hook;
}
#endif

RequestFileWriter::RequestFileWriter(std::filesystem::path path, size_t max_bytes,
                                     size_t max_lines, int64_t expected_uid)
    : path_(std::move(path)),
      max_bytes_(max_bytes),
      max_lines_(max_lines),
      expected_uid_(expected_uid) {
  sync_thread_ = std::thread([this] { SyncLoop(); });
}

RequestFileWriter::~RequestFileWriter() {
  {
    std::lock_guard<std::mutex> lock(sync_mutex_);
    sync_stop_ = true;
  }
  sync_cv_.notify_all();
  if (sync_thread_.joinable()) sync_thread_.join();
}

void RequestFileWriter::QueueSync() {
  {
    std::lock_guard<std::mutex> lock(sync_mutex_);
    sync_pending_ = true;
  }
  sync_cv_.notify_one();
}

void RequestFileWriter::SyncLoop() {
  for (;;) {
    std::unique_lock<std::mutex> lock(sync_mutex_);
    sync_cv_.wait(lock, [&] { return sync_stop_ || sync_pending_; });
    if (sync_pending_) {
      sync_pending_ = false;
      lock.unlock();
      SyncSpoolFile(path_, expected_uid_);
      continue;
    }
    if (sync_stop_) break;
  }
}

bool RequestFileWriter::Append(const std::string& line) {
  if (line.empty() || line.find_first_of(std::string("\r\n\0", 3)) != std::string::npos)
    return false;
  if (line.size() + 1 > max_bytes_ || max_lines_ == 0) return false;
  const std::string text = line + "\n";
  bool ok = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
#ifdef _WIN32
    HANDLE h = CreateFileW(path_.c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
      ok = SpoolHandleAllowed(h);
      LARGE_INTEGER size{};
      if (ok) ok = GetFileSizeEx(h, &size) && size.QuadPart >= 0;
      std::string existing;
      if (ok && size.QuadPart > 0) {
        existing.resize(static_cast<size_t>(size.QuadPart));
        LARGE_INTEGER zero{};
        DWORD read = 0;
        ok = SetFilePointerEx(h, zero, nullptr, FILE_BEGIN) &&
             ReadFile(h, existing.data(), static_cast<DWORD>(existing.size()), &read, nullptr) &&
             read == existing.size();
      }
      std::string combined;
      if (ok) {
        if (!existing.empty() && existing.back() != '\n') combined += "\n";
        combined += text;
        size_t lines = 0;
        for (char c : existing) if (c == '\n') ++lines;
        if (!existing.empty() && existing.back() != '\n') ++lines;
        if (lines + 1 > max_lines_ ||
            static_cast<uint64_t>(size.QuadPart) + combined.size() > max_bytes_)
          ok = false;
      }
      if (ok) {
        LARGE_INTEGER zero{};
        DWORD written = 0;
        ok = SetFilePointerEx(h, zero, nullptr, FILE_END) &&
             WriteFile(h, combined.data(), static_cast<DWORD>(combined.size()), &written,
                       nullptr) &&
             written == combined.size();
      }
      CloseHandle(h);
    }
#else
    const int fd = open(path_.c_str(), O_RDWR | O_APPEND | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd >= 0) {
      struct stat st{};
      ok = fstat(fd, &st) == 0 && SpoolStatAllowed(st, expected_uid_) && st.st_size >= 0;
      std::string existing;
      if (ok && st.st_size > 0) {
        existing.resize(static_cast<size_t>(st.st_size));
        ssize_t got = 0;
        while (ok && got < st.st_size) {
          const ssize_t n = pread(fd, existing.data() + got,
                                  static_cast<size_t>(st.st_size - got), got);
          if (n < 0 && errno == EINTR) continue;
          if (n <= 0) ok = false;
          else got += n;
        }
      }
      std::string combined;
      if (ok) {
        if (!existing.empty() && existing.back() != '\n') combined += "\n";
        combined += text;
        size_t lines = 0;
        for (char c : existing) if (c == '\n') ++lines;
        if (!existing.empty() && existing.back() != '\n') ++lines;
        if (lines + 1 > max_lines_ ||
            static_cast<uint64_t>(st.st_size) + combined.size() > max_bytes_)
          ok = false;
      }
      if (ok) {
        size_t offset = 0;
        while (ok && offset < combined.size()) {
          const ssize_t n = write(fd, combined.data() + offset, combined.size() - offset);
          if (n < 0 && errno == EINTR) continue;
          if (n <= 0) ok = false;
          else offset += static_cast<size_t>(n);
        }
      }
      if (close(fd) != 0) ok = false;
    }
#endif
  }
  if (ok) QueueSync();
  return ok;
}

bool RequestFileWriter::Clear() {
  bool ok = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
#ifdef _WIN32
    HANDLE h = CreateFileW(path_.c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
      ok = SpoolHandleAllowed(h);
      if (ok) {
        LARGE_INTEGER zero{};
        ok = SetFilePointerEx(h, zero, nullptr, FILE_BEGIN) && SetEndOfFile(h);
      }
      CloseHandle(h);
    }
#else
    const int fd = open(path_.c_str(), O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd >= 0) {
      struct stat st{};
      ok = fstat(fd, &st) == 0 && SpoolStatAllowed(st, expected_uid_);
      if (ok) ok = ftruncate(fd, 0) == 0;
      if (close(fd) != 0) ok = false;
    }
#endif
  }
  if (ok) QueueSync();
  return ok;
}

bool RequestFileWriter::ClearConsumed(uint64_t consumed_bytes) {
  if (consumed_bytes == 0) return true;
  bool ok = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
#ifdef _WIN32
    HANDLE h = CreateFileW(path_.c_str(), GENERIC_READ | GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
      ok = SpoolHandleAllowed(h);
      LARGE_INTEGER size{};
      if (ok) ok = GetFileSizeEx(h, &size) && size.QuadPart >= 0;
      if (ok && static_cast<uint64_t>(size.QuadPart) <= consumed_bytes) {
        LARGE_INTEGER zero{};
        ok = SetFilePointerEx(h, zero, nullptr, FILE_BEGIN) && SetEndOfFile(h);
      } else if (ok) {
        const size_t rest_size = static_cast<size_t>(size.QuadPart) -
                                 static_cast<size_t>(consumed_bytes);
        std::string rest(rest_size, '\0');
        LARGE_INTEGER offset{};
        offset.QuadPart = static_cast<LONGLONG>(consumed_bytes);
        DWORD got = 0;
        ok = SetFilePointerEx(h, offset, nullptr, FILE_BEGIN) &&
             ReadFile(h, rest.data(), static_cast<DWORD>(rest.size()), &got, nullptr) &&
             got == rest.size();
        if (ok) {
          LARGE_INTEGER zero{};
          DWORD written = 0;
          ok = SetFilePointerEx(h, zero, nullptr, FILE_BEGIN) &&
               WriteFile(h, rest.data(), static_cast<DWORD>(rest.size()), &written, nullptr) &&
               written == rest.size() && SetEndOfFile(h);
        }
      }
      CloseHandle(h);
    }
#else
    const int fd = open(path_.c_str(), O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd >= 0) {
      struct stat st{};
      ok = fstat(fd, &st) == 0 && SpoolStatAllowed(st, expected_uid_) && st.st_size >= 0;
      if (ok && static_cast<uint64_t>(st.st_size) <= consumed_bytes) {
        ok = ftruncate(fd, 0) == 0;
      } else if (ok) {
        const size_t remaining = static_cast<size_t>(st.st_size) -
                                 static_cast<size_t>(consumed_bytes);
        std::string rest(remaining, '\0');
        ssize_t got = 0;
        while (ok && got < static_cast<ssize_t>(remaining)) {
          const ssize_t n = pread(fd, rest.data() + got, remaining - static_cast<size_t>(got),
                                  static_cast<off_t>(consumed_bytes) + got);
          if (n < 0 && errno == EINTR) continue;
          if (n <= 0) ok = false;
          else got += n;
        }
        size_t offset = 0;
        while (ok && offset < rest.size()) {
          const ssize_t n = pwrite(fd, rest.data() + offset, rest.size() - offset,
                                   static_cast<off_t>(offset));
          if (n < 0 && errno == EINTR) continue;
          if (n <= 0) ok = false;
          else offset += static_cast<size_t>(n);
        }
        if (ok) ok = ftruncate(fd, static_cast<off_t>(rest.size())) == 0;
      }
      if (close(fd) != 0) ok = false;
    }
#endif
  }
  if (ok) QueueSync();
  return ok;
}

// ------------------------------------------------------ log and status ----

std::string MaskAddress(const std::string& address, bool full_addresses) {
  return larecomp::online::LogAddress(address, full_addresses);
}

std::string SummaryLine(const std::string& action, const std::string& service,
                        const std::string& cls, const std::string& address,
                        uint64_t count, bool full_addresses) {
  return action + " service=" + service + " class=" + cls +
         " addr=" + MaskAddress(address, full_addresses) + " count=" + std::to_string(count);
}

void Counters::Add(const std::string& name, uint64_t delta) {
  std::lock_guard<std::mutex> lock(mutex_);
  values_[name] += delta;
}

void Counters::Set(const std::string& name, uint64_t value) {
  std::lock_guard<std::mutex> lock(mutex_);
  values_[name] = value;
}

uint64_t Counters::Get(const std::string& name) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = values_.find(name);
  return it == values_.end() ? 0 : it->second;
}

std::map<std::string, uint64_t> Counters::Snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return values_;
}

std::string Counters::Json() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::string out = "{";
  bool first = true;
  for (const auto& [name, value] : values_) {
    if (!first) out += ",";
    first = false;
    out += JsonString(name) + ":" + std::to_string(value);
  }
  out += "}";
  return out;
}

RateLimitedLog::RateLimitedLog(size_t max_keys, int64_t interval_ms, Clock clock)
    : max_keys_(max_keys == 0 ? 1 : max_keys),
      interval_ms_(interval_ms < 0 ? 0 : interval_ms),
      clock_(clock ? std::move(clock) : DefaultClock()) {}

bool RateLimitedLog::Allow(const std::string& key, uint64_t* suppressed_count) {
  std::lock_guard<std::mutex> lock(mutex_);
  const int64_t now_ms = clock_ ? clock_() : SteadyNowMs();
  auto it = entries_.find(key);
  if (it != entries_.end()) {
    if (now_ms >= it->second.last_ms &&
        now_ms - it->second.last_ms < interval_ms_) {
      ++it->second.suppressed;
      ++stats_.suppressed;
      return false;
    }
    if (suppressed_count) *suppressed_count = it->second.suppressed + 1;
    it->second.suppressed = 0;
    it->second.last_ms = now_ms;
    ++stats_.emitted;
    return true;
  }
  if (entries_.size() >= max_keys_) {
    auto oldest = entries_.begin();
    for (auto scan = entries_.begin(); scan != entries_.end(); ++scan) {
      if (scan->second.last_ms < oldest->second.last_ms) oldest = scan;
    }
    entries_.erase(oldest);
    ++stats_.evicted;
  }
  entries_.emplace(key, Entry{now_ms, 0});
  if (suppressed_count) *suppressed_count = 1;
  ++stats_.emitted;
  return true;
}

RateLimitedLogStats RateLimitedLog::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  RateLimitedLogStats out = stats_;
  out.keys = entries_.size();
  return out;
}

size_t RateLimitedLog::size() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return entries_.size();
}

}  // namespace larecomp::online::abuse
