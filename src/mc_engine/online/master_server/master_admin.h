#pragma once
//
// Admin panel of the master server. Off unless the master is started with
// --admin-port. It is its own listener, always bound to 127.0.0.1, with its own
// key file (master_admin.key in the data directory); the public port never
// serves it. The page shows the listed relays, probe and announce counters, the
// load on the HTTP and nick registry sides, nick registrations per day against
// their caps, pending nick transfers and a nick lookup. Nicks are read-only.
// The one action is hiding a relay from the public list (stored in
// master_hidden_relays.txt, written atomically) and showing it again.
//

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "../admin_ui.h"
#include "../durable_file.h"
#include "../protocol/browser_protocol.h"
#include "../rate_my_ride/rmr_net.h"
#include "../relay_server/relay_admin_key.h"
#include "../server_status.h"
#include "../server_version.h"
#include "identity_registry.h"
#include "master_panel_page.h"

namespace larecomp::master_admin {

// Counted with relaxed increments on the paths that already exist. Bounded: a
// fixed set of integers.
struct Counters {
  std::atomic<uint64_t> announces_received{0};
  std::atomic<uint64_t> refused_allowlist{0};
  std::atomic<uint64_t> refused_malformed{0};
  std::atomic<uint64_t> refused_rate{0};
  std::atomic<uint64_t> refused_list_full{0};
  std::atomic<uint64_t> refused_source_cap{0};
  std::atomic<uint64_t> probe_timeouts{0};
  std::atomic<uint64_t> details_unmatched{0};
  std::atomic<uint64_t> details_bad_proof{0};
  std::atomic<uint64_t> details_accepted{0};
  std::atomic<uint64_t> http_requests{0};
};
inline Counters& C() {
  static Counters counters;
  return counters;
}

struct Listed {
  std::string key;  // "host:port", the listing's identity
  std::string name;
  std::string announcer;
  int players = 0;
  int rooms = 0;
  int64_t verified_ms = 0;  // the master's monotonic clock
  bool hidden = false;
};
struct Snap {
  std::vector<Listed> relays;
  size_t pending = 0;
  size_t to_resolve = 0;
  int64_t now_ms = 0;
};
using SnapshotFn = std::function<void(Snap&)>;

constexpr size_t kMaxHidden = 256;
constexpr size_t kMaxSamples = 360;
constexpr size_t kMaxNickBytes = 64;

inline bool ValidRelayKey(const std::string& key) {
  if (key.empty() || key.size() > 270) return false;
  for (const char c : key)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' ||
          c == ':' || c == '-' || c == '_' || c == '[' || c == ']'))
      return false;
  return true;
}

// The relays an operator hid from the public list. Kept in a small text file, one
// "host:port" per line, replaced atomically on every change.
class HiddenStore {
 public:
  void Open(const std::filesystem::path& path) {
    std::lock_guard<std::mutex> wl(write_mtx_);
    path_ = path;
    std::set<std::string> keys;
    std::FILE* f = path.empty() ? nullptr : std::fopen(path.string().c_str(), "rb");
    if (f) {
      std::string text;
      char buf[1024];
      size_t n;
      while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0 && text.size() < 128 * 1024) text.append(buf, n);
      std::fclose(f);
      size_t pos = 0;
      while (pos < text.size() && keys.size() < kMaxHidden) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (ValidRelayKey(line)) keys.insert(line);
      }
    }
    Publish(std::make_shared<const std::set<std::string>>(std::move(keys)));
  }
  // Read by the public listing while it holds its own lock: a pointer copy under a
  // tiny lock, never a disk write.
  bool Has(const std::string& key) const { return Current()->count(key) != 0; }
  size_t Size() const { return Current()->size(); }
  // False (and nothing changed) when the file cannot be written or the list is full.
  bool Set(const std::string& key, bool hide, std::string* why) {
    std::lock_guard<std::mutex> wl(write_mtx_);
    std::set<std::string> next = *Current();
    if (hide) {
      if (next.size() >= kMaxHidden && !next.count(key)) {
        *why = "too many hidden relays";
        return false;
      }
      next.insert(key);
    } else {
      next.erase(key);
    }
    if (next == *Current()) return true;
    std::string text;
    for (const auto& k : next) text += k + "\n";
    if (!path_.empty() && !larecomp::online::DurableWrite(path_, text)) {
      *why = "cannot write the hidden list";
      return false;
    }
    Publish(std::make_shared<const std::set<std::string>>(std::move(next)));
    return true;
  }

 private:
  using Keys = std::shared_ptr<const std::set<std::string>>;
  Keys Current() const {
    std::lock_guard<std::mutex> lk(ptr_mtx_);
    return keys_ ? keys_ : std::make_shared<const std::set<std::string>>();
  }
  void Publish(Keys next) {
    std::lock_guard<std::mutex> lk(ptr_mtx_);
    keys_ = std::move(next);
  }
  std::mutex write_mtx_;
  mutable std::mutex ptr_mtx_;
  std::filesystem::path path_;
  Keys keys_;
};
inline HiddenStore& Hidden() {
  static HiddenStore store;
  return store;
}

inline bool ConstTimeEqual(const std::string& a, const std::string& b) {
  unsigned diff = static_cast<unsigned>(a.size() ^ b.size());
  const size_t n = (std::max)(a.size(), b.size());
  for (size_t i = 0; i < n; ++i)
    diff |= static_cast<unsigned>((i < a.size() ? static_cast<uint8_t>(a[i]) : 0) ^
                                  (i < b.size() ? static_cast<uint8_t>(b[i]) : 0));
  return diff == 0;
}

inline std::string LowerAscii(std::string s) {
  for (char& c : s)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return s;
}

class Admin {
 public:
  struct Sample {
    int64_t t = 0;  // unix seconds
    int relays = 0, players = 0, rooms = 0;
    double http_rps = 0, reg_rps = 0;
  };

  ~Admin() { Stop(); }

  // `external_stop` is the program's own stop flag; it is watched, never written.
  bool Start(uint16_t port, const std::filesystem::path& dir, SnapshotFn snapshot,
             larecomp::identity::Registry* registry, const std::atomic<bool>* external_stop,
             std::string* error, int sample_every_ms = 10000) {
    if (port == 0) {
      *error = "--admin-port needs a port from 1 to 65535";
      return false;
    }
    if (!larecomp::online::LoadOrCreateAdminKey(dir / "master_admin.key", key_)) {
      *error = "cannot securely load " + (dir / "master_admin.key").string();
      return false;
    }
    port_ = port;
    snapshot_ = std::move(snapshot);
    registry_ = registry;
    external_stop_ = external_stop;
    sample_every_ms_ = sample_every_ms;
    Hidden().Open(dir / "master_hidden_relays.txt");
    started_ = std::chrono::steady_clock::now();
    stop_.store(false);
    listener_ = std::thread([this] {
      std::string err;
      const auto handler = [this](const rmr::net::HttpRequest& req, rmr::net::HttpResponse& res) {
        Handle(req, res);
      };
      if (!rmr::net::Serve(port_, handler, stop_, &err, 0x7F000001u, 8, rmr::net::kServerReadTimeoutMs, 1024,
                           1024 * 1024)) {
        std::printf("[master] admin panel cannot listen on 127.0.0.1:%u: %s\n", unsigned(port_), err.c_str());
        failed_.store(true);
      }
    });
    sampler_ = std::thread([this] { SampleLoop(); });
    return true;
  }
  bool failed() const { return failed_.load(); }
  const std::string& key() const { return key_; }

  void Stop() {
    stop_.store(true);
    if (listener_.joinable()) listener_.join();
    if (sampler_.joinable()) sampler_.join();
  }

  // Everything the listener answers. Public so the host test can call it too.
  void Handle(const rmr::net::HttpRequest& req, rmr::net::HttpResponse& res) {
    std::string path = req.path, query;
    if (const size_t q = path.find('?'); q != std::string::npos) {
      query = path.substr(q + 1);
      path.resize(q);
    }
    const auto header = [&](const char* name) {
      for (const auto& h : req.headers)
        if (LowerAscii(h.first) == name) return h.second;
      return std::string();
    };
    const auto fail = [&](int status, const char* text) {
      res.status = status;
      res.content_type = std::string("text/plain; charset=utf-8") + Extra();
      res.body.assign(text, text + std::strlen(text));
    };
    if (!larecomp::online::IsLoopbackPeer(req.peer)) return fail(404, "not found\n");
    // A page on another site can make the browser send requests here; one with a
    // different name for this address (DNS rebinding) carries another Host.
    const std::string host = LowerAscii(header("host"));
    const std::string want_port = ":" + std::to_string(port_);
    if (host != "127.0.0.1" + want_port && host != "localhost" + want_port) return fail(403, "bad host\n");
    const std::string origin = header("origin");
    if (!origin.empty() && LowerAscii(origin) != "http://" + host) return fail(403, "bad origin\n");
    if (req.method == "POST" && origin.empty()) return fail(403, "origin required\n");

    if (path == "/" && req.method == "GET") {
      res.content_type = std::string("text/html; charset=utf-8") + Extra();
      const std::string& page = larecomp::master_admin::PanelHtml();
      res.body.assign(page.begin(), page.end());
      return;
    }
    if (path.rfind("/api/", 0) != 0) return fail(404, "not found\n");
    if (!ConstTimeEqual(header("x-panel-key"), key_)) {
      res.status = 401;
      res.content_type = std::string("application/json") + Extra();
      const std::string b = "{\"error\":\"key\"}";
      res.body.assign(b.begin(), b.end());
      return;
    }
    std::string body;
    res.content_type = std::string("application/json") + Extra();
    if (path == "/api/state" && req.method == "GET") {
      body = StateJson();
    } else if (path == "/api/nick" && req.method == "GET") {
      body = NickJson(QueryValue(query, "name"));
    } else if ((path == "/api/hide" || path == "/api/unhide") && req.method == "POST") {
      std::string text(req.body.begin(), req.body.end());
      if (text.rfind("relay=", 0) != 0 || !ValidRelayKey(text.substr(6))) {
        res.status = 400;
        body = "{\"error\":\"bad relay\"}";
      } else {
        const std::string relay = text.substr(6);
        std::string why;
        if (!Hidden().Set(relay, path == "/api/hide", &why)) {
          res.status = 500;
          body = "{\"error\":" + larecomp::online::JsonString(why) + "}";
        } else {
          body = "{\"ok\":true,\"hidden\":" + std::to_string(Hidden().Size()) + "}";
        }
      }
    } else if (path == "/api/state" || path == "/api/nick" || path == "/api/hide" || path == "/api/unhide") {
      res.status = 405;
      body = "{\"error\":\"method\"}";
    } else {
      res.status = 404;
      body = "{\"error\":\"not found\"}";
    }
    res.body.assign(body.begin(), body.end());
  }

  std::vector<Sample> Samples() const {
    std::lock_guard<std::mutex> lk(sample_mtx_);
    return std::vector<Sample>(samples_.begin(), samples_.end());
  }

 private:
  // The rmr HTTP server writes the content type into the response head as-is, so
  // the fixed security headers ride on it.
  static std::string Extra() { return std::string("\r\n") + larecomp::online::admin_ui::SecurityHeaders(); }

  static std::string QueryValue(const std::string& q, const char* name) {
    const std::string tag = std::string(name) + "=";
    size_t pos = 0;
    while (pos <= q.size()) {
      size_t end = q.find('&', pos);
      if (end == std::string::npos) end = q.size();
      if (q.compare(pos, tag.size(), tag) == 0) {
        std::string raw = q.substr(pos + tag.size(), end - pos - tag.size()), out;
        for (size_t i = 0; i < raw.size() && out.size() < kMaxNickBytes * 3; ++i) {
          if (raw[i] == '%' && i + 2 < raw.size() + 0 && std::isxdigit(static_cast<unsigned char>(raw[i + 1])) &&
              std::isxdigit(static_cast<unsigned char>(raw[i + 2]))) {
            out += static_cast<char>(std::stoi(raw.substr(i + 1, 2), nullptr, 16));
            i += 2;
          } else if (raw[i] == '+') {
            out += ' ';
          } else {
            out += raw[i];
          }
        }
        return out;
      }
      pos = end + 1;
    }
    return std::string();
  }

  static int64_t AgeSeconds(int64_t now_ms, int64_t then_ms) { return now_ms > then_ms ? (now_ms - then_ms) / 1000 : 0; }
  static std::string I(int64_t v) { return std::to_string(v); }
  static std::string D(double v) {
    char b[32];
    std::snprintf(b, sizeof(b), "%.2f", v);
    return b;
  }

  // Counts and addresses are copied under the lock by the snapshot callback; the
  // text is built here, with no lock held.
  Snap Take() const {
    Snap s;
    snapshot_(s);
    for (auto& r : s.relays) r.hidden = Hidden().Has(r.key);
    return s;
  }

  std::string StateJson() const {
    const Snap snap = Take();
    const larecomp::identity::Registry::Stats reg = registry_->GetStats();
    const std::vector<Sample> samples = Samples();
    const int64_t unix_now = static_cast<int64_t>(std::time(nullptr));
    std::string o = "{\"now\":" + I(unix_now) + ",\"uptime_s\":" +
        I(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started_).count()) +
        ",\"version\":" + larecomp::online::JsonString(larecomp::online::kServerVersion) +
        ",\"ttl_s\":" + I(larecomp::browser::kListingTtlSec) + ",\"relays\":[";
    for (size_t i = 0; i < snap.relays.size(); ++i) {
      const Listed& r = snap.relays[i];
      if (i) o += ',';
      o += "{\"k\":" + larecomp::online::JsonString(r.key) + ",\"name\":" + larecomp::online::JsonString(r.name) +
           ",\"from\":" + larecomp::online::JsonString(r.announcer) + ",\"players\":" + I(r.players) +
           ",\"rooms\":" + I(r.rooms) + ",\"age_s\":" + I(AgeSeconds(snap.now_ms, r.verified_ms)) +
           ",\"hidden\":" + (r.hidden ? "true" : "false") + "}";
    }
    const Counters& c = C();
    o += "],\"hidden_total\":" + I(static_cast<int64_t>(Hidden().Size())) + ",\"pending\":" + I(static_cast<int64_t>(snap.pending)) +
         ",\"to_resolve\":" + I(static_cast<int64_t>(snap.to_resolve)) + ",\"announce\":{\"received\":" +
         I(static_cast<int64_t>(c.announces_received.load())) + ",\"refused_allowlist\":" + I(static_cast<int64_t>(c.refused_allowlist.load())) +
         ",\"refused_malformed\":" + I(static_cast<int64_t>(c.refused_malformed.load())) +
         ",\"refused_rate\":" + I(static_cast<int64_t>(c.refused_rate.load())) +
         ",\"refused_list_full\":" + I(static_cast<int64_t>(c.refused_list_full.load())) +
         ",\"refused_source_cap\":" + I(static_cast<int64_t>(c.refused_source_cap.load())) +
         ",\"probe_timeouts\":" + I(static_cast<int64_t>(c.probe_timeouts.load())) + ",\"answers_unmatched\":" +
         I(static_cast<int64_t>(c.details_unmatched.load())) + ",\"answers_bad_proof\":" + I(static_cast<int64_t>(c.details_bad_proof.load())) +
         ",\"answers_accepted\":" + I(static_cast<int64_t>(c.details_accepted.load())) + ",\"http_requests\":" +
         I(static_cast<int64_t>(c.http_requests.load())) + "},\"registry\":{\"nicks\":" + I(static_cast<int64_t>(reg.nicks)) +
         ",\"pending_transfers\":" + I(static_cast<int64_t>(reg.pending_transfers)) + ",\"day_count\":" + I(reg.day_count) +
         ",\"day_start\":" + I(reg.day_window_start) + ",\"day_cap\":" + I(reg.day_cap) + ",\"ip_cap\":" + I(reg.ip_cap) +
         ",\"tracked_ips\":" + I(static_cast<int64_t>(reg.tracked_ips)) + ",\"requests\":" + I(static_cast<int64_t>(reg.requests)) +
         ",\"replies\":[";
    for (size_t i = 0; i < reg.replies.size(); ++i) {
      if (i) o += ',';
      o += "[" + larecomp::online::JsonString(reg.replies[i].first) + "," + I(static_cast<int64_t>(reg.replies[i].second)) + "]";
    }
    o += "],\"per_day\":[";
    for (size_t i = 0; i < reg.created_per_day.size(); ++i) {
      if (i) o += ',';
      o += "[" + I(reg.created_per_day[i].first) + "," + I(reg.created_per_day[i].second) + "]";
    }
    o += "]},\"samples\":[";
    for (size_t i = 0; i < samples.size(); ++i) {
      const Sample& s = samples[i];
      if (i) o += ',';
      o += "[" + I(s.t) + "," + I(s.relays) + "," + I(s.players) + "," + I(s.rooms) + "," + D(s.http_rps) + "," + D(s.reg_rps) + "]";
    }
    o += "]}";
    return o;
  }

  // Shows a nick's dates and a short fingerprint of its key; never the key, the
  // recovery data or a ticket.
  std::string NickJson(const std::string& name) const {
    if (name.empty() || name.size() > kMaxNickBytes) return "{\"error\":\"enter a nick\"}";
    const auto info = registry_->Lookup(name);
    if (!info.found) return "{\"found\":false}";
    return "{\"found\":true,\"display\":" + larecomp::online::JsonString(info.display) +
           ",\"fingerprint\":" + larecomp::online::JsonString(info.fingerprint) + ",\"created\":" + I(info.created) +
           ",\"last_seen\":" + I(info.last_seen) + ",\"pending_until\":" + I(info.pending_until) +
           ",\"expired\":" + (info.expired ? "true" : "false") + "}";
  }

  void SampleLoop() {
    uint64_t last_http = C().http_requests.load(), last_reg = registry_->GetStats().requests;
    auto last = std::chrono::steady_clock::now() - std::chrono::milliseconds(sample_every_ms_);
    while (!stop_.load()) {
      if (external_stop_ && external_stop_->load()) {
        stop_.store(true);
        break;
      }
      const auto now = std::chrono::steady_clock::now();
      if (now - last >= std::chrono::milliseconds(sample_every_ms_)) {
        const double secs = (std::max)(0.001, std::chrono::duration<double>(now - last).count());
        last = now;
        Snap snap;
        snapshot_(snap);
        Sample s;
        s.t = static_cast<int64_t>(std::time(nullptr));
        s.relays = static_cast<int>(snap.relays.size());
        for (const auto& r : snap.relays) {
          s.players += r.players;
          s.rooms += r.rooms;
        }
        const uint64_t http = C().http_requests.load(), reg = registry_->GetStats().requests;
        s.http_rps = double(http - last_http) / secs;
        s.reg_rps = double(reg - last_reg) / secs;
        last_http = http;
        last_reg = reg;
        std::lock_guard<std::mutex> lk(sample_mtx_);
        samples_.push_back(s);
        if (samples_.size() > kMaxSamples) samples_.pop_front();
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }

  uint16_t port_ = 0;
  std::string key_;
  SnapshotFn snapshot_;
  larecomp::identity::Registry* registry_ = nullptr;
  const std::atomic<bool>* external_stop_ = nullptr;
  int sample_every_ms_ = 10000;
  std::chrono::steady_clock::time_point started_;
  std::atomic<bool> stop_{true};
  std::atomic<bool> failed_{false};
  std::thread listener_, sampler_;
  mutable std::mutex sample_mtx_;
  std::deque<Sample> samples_;
};

}  // namespace larecomp::master_admin
