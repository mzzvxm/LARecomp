// Host tests for the shared abuse core: bounded multi-scope buckets,
// pressure hysteresis, ban parsing/reloading, safe request spool writer,
// counters and masked bounded-rate logging. No sockets, no real clock.
#include "server_abuse.h"

#include <chrono>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <future>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace larecomp::online::abuse;

namespace {

int g_failures = 0;
void Check(bool ok, const std::string& what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what.c_str());
    ++g_failures;
  }
}

fs::path ScratchDir(const char* name) {
  const fs::path p = fs::temp_directory_path() /
      ("larecomp_abuse_core_" + std::string(name) + "_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::error_code ec;
  fs::create_directories(p, ec);
  return p;
}

std::string FileText(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string Hex64(char fill) {
  std::string s(64, fill);
  return s;
}

void TestBucketsAndPressure() {
  int64_t now = 0;
  auto clock = [&] { return now; };
  LimiterOptions options;
  options.max_buckets = 8;
  options.bucket_idle_ms = 100000;
  options.policies[static_cast<size_t>(BucketClass::kRead)] = {2.0, 2.0, false};
  options.policies[static_cast<size_t>(BucketClass::kUpload)] = {1.0, 2.0, false};
  options.policies[static_cast<size_t>(BucketClass::kProvenGame)] = {5.0, 5.0, false};
  options.policies[static_cast<size_t>(BucketClass::kWrite)] = {10.0, 10.0, true, 0.5, 0.25};
  Limiter limiter(options, clock);

  now = 1000;
  Check(limiter.Consume(BucketScope::kAddress, BucketClass::kRead, 42).allowed,
        "a fresh bucket allows its first token");
  Check(limiter.Consume(BucketScope::kAddress, BucketClass::kRead, 42).allowed,
        "a fresh bucket allows its burst");
  const ConsumeResult third =
      limiter.Consume(BucketScope::kAddress, BucketClass::kRead, 42);
  Check(!third.allowed && third.retry_after_ms > 0 && third.retry_after_ms <= 500,
        "a depleted bucket refuses with a retry delay");
  now += 250;
  Check(!limiter.Consume(BucketScope::kAddress, BucketClass::kRead, 42).allowed,
        "a quarter of the refill is not enough");
  now += 250;
  Check(limiter.Consume(BucketScope::kAddress, BucketClass::kRead, 42).allowed,
        "the bucket refills with the fake clock");
  now += 10000;
  Check(limiter.Consume(BucketScope::kAddress, BucketClass::kRead, 42).allowed &&
            limiter.Consume(BucketScope::kAddress, BucketClass::kRead, 42).allowed &&
            !limiter.Consume(BucketScope::kAddress, BucketClass::kRead, 42).allowed,
        "refill is capped at the burst");
  Check(limiter.DropCount(BucketClass::kRead) == 3,
        "drops are counted per class");

  // Multi-scope: address buckets are fresh but a shared /24 bucket refuses.
  LimiterOptions net_options;
  net_options.max_buckets = 16;
  net_options.bucket_idle_ms = 100000;
  net_options.policies[static_cast<size_t>(BucketClass::kUpload)] = {1.0, 2.0, false};
  Limiter net_limiter(net_options, clock);
  now = 11000;
  const uint32_t net = 0xCB007100u;  // 203.0.113.0/24
  auto request = [&](uint32_t ip) {
    return net_limiter.Consume(
        {{BucketScope::kAddress, Ipv4AddressKey(ip)},
         {BucketScope::kNetwork, Ipv4Net24Key(ip)},
         {BucketScope::kOwner, ip}},
        BucketClass::kUpload);
  };
  Check(request(net | 1).allowed && request(net | 2).allowed,
        "two addresses on one /24 pass the first requests");
  Check(!request(net | 3).allowed,
        "the shared /24 bucket refuses its third request across addresses");
  Check(request(0xCB007200u | 1).allowed,
        "a different /24 still passes");
  Check(net_limiter.DropCount(BucketClass::kUpload) == 1,
        "network refusal is counted");

  LimiterOptions scaled_options;
  scaled_options.max_buckets = 16;
  scaled_options.bucket_idle_ms = 100000;
  scaled_options.policies[static_cast<size_t>(BucketClass::kUpload)] = {1.0, 1.0, false};
  scaled_options.scope_scale[static_cast<size_t>(BucketScope::kNetwork)] = 4.0;
  Limiter scaled_limiter(scaled_options, clock);
  now = 12000;
  int scaled_allowed = 0;
  for (uint32_t host = 1; host <= 4; ++host) {
    if (scaled_limiter.Consume({{BucketScope::kAddress, Ipv4AddressKey(net | host)},
                                {BucketScope::kNetwork, Ipv4Net24Key(net | host)}},
                               BucketClass::kUpload).allowed)
      ++scaled_allowed;
  }
  Check(scaled_allowed == 4,
        "scope scale gives the shared /24 a looser budget than one address");
  Check(!scaled_limiter.Consume({{BucketScope::kAddress, Ipv4AddressKey(net | 5)},
                                 {BucketScope::kNetwork, Ipv4Net24Key(net | 5)}},
                                BucketClass::kUpload).allowed &&
            scaled_limiter.Consume({{BucketScope::kAddress, Ipv4AddressKey(0xCB007301u)},
                                    {BucketScope::kNetwork, Ipv4Net24Key(0xCB007301u)}},
                                   BucketClass::kUpload).allowed,
        "the scaled /24 refuses its fifth address while another /24 passes");

  // Bounded eviction keeps other entries and never clears the table.
  LimiterOptions evict_options;
  evict_options.max_buckets = 2;
  evict_options.bucket_idle_ms = 1000000;
  evict_options.policies[static_cast<size_t>(BucketClass::kRead)] = {0.001, 1.0, false};
  Limiter evict(evict_options, clock);
  now = 0;
  Check(evict.Consume(BucketScope::kAddress, BucketClass::kRead, 1).allowed,
        "first eviction fixture bucket");
  now = 1;
  Check(evict.Consume(BucketScope::kAddress, BucketClass::kRead, 2).allowed,
        "second eviction fixture bucket");
  now = 2;
  Check(evict.Consume(BucketScope::kAddress, BucketClass::kRead, 3).allowed,
        "eviction makes room for a new bucket");
  const LimiterStats ev = evict.stats();
  Check(evict.bucket_count() == 2 && ev.peak_buckets == 2 && ev.evictions == 1,
        "the bucket table stays bounded and records eviction");
  Check(!evict.Consume(BucketScope::kAddress, BucketClass::kRead, 2).allowed,
        "eviction does not reset the remaining buckets");
  now = 3;
  Check(evict.Consume(BucketScope::kAddress, BucketClass::kRead, 4).allowed,
        "a further new bucket evicts the oldest again");
  Check(evict.bucket_count() == 2, "the table never grows past its cap");

  // Expiry sweep releases idle buckets.
  LimiterOptions expire_options;
  expire_options.max_buckets = 4;
  expire_options.bucket_idle_ms = 1000;
  expire_options.policies[static_cast<size_t>(BucketClass::kRead)] = {1.0, 1.0, false};
  Limiter expire(expire_options, clock);
  now = 1000;
  Check(expire.Consume(BucketScope::kAddress, BucketClass::kRead, 7).allowed,
        "expiry fixture bucket");
  Check(expire.bucket_count() == 1, "expiry fixture has one bucket");
  now = 2000;
  Check(expire.Consume(BucketScope::kAddress, BucketClass::kRead, 8).allowed,
        "a new bucket after the idle interval");
  Check(expire.stats().expired >= 1 && expire.bucket_count() == 1,
        "an idle bucket expires on sweep");

  // Pressure hysteresis and discretionary scaling.
  PressureState pressure;
  Check(pressure.Observe(0.80, 100) == PressureLevel::kBusy &&
            pressure.transitions() == 1 && pressure.since_ms() == 100,
        "pressure enters busy");
  Check(pressure.Observe(0.60, 200) == PressureLevel::kBusy &&
            pressure.transitions() == 1,
        "pressure keeps busy between the leave and enter thresholds");
  Check(pressure.Observe(0.50, 300) == PressureLevel::kNormal &&
            pressure.transitions() == 2,
        "pressure leaves busy at the lower threshold");
  Check(pressure.Observe(0.95, 400) == PressureLevel::kCritical &&
            pressure.transitions() == 3,
        "high load jumps to critical");
  Check(pressure.Observe(0.75, 500) == PressureLevel::kCritical &&
            pressure.transitions() == 3,
        "critical stays until its leave threshold");
  Check(pressure.Observe(0.70, 600) == PressureLevel::kBusy &&
            pressure.transitions() == 4,
        "critical drops to busy with hysteresis");
  Check(pressure.Observe(0.40, 700) == PressureLevel::kNormal &&
            pressure.transitions() == 5,
        "busy leaves at its lower threshold");
  Check(pressure.Observe(0.80, 800) == PressureLevel::kBusy,
        "pressure can enter busy again");

  LimiterOptions p_options;
  p_options.max_buckets = 16;
  p_options.bucket_idle_ms = 100000;
  p_options.policies[static_cast<size_t>(BucketClass::kProvenGame)] = {10.0, 10.0, false};
  p_options.policies[static_cast<size_t>(BucketClass::kWrite)] = {10.0, 10.0, true, 0.5, 0.25};
  Limiter p_limiter(p_options, clock);
  now = 100;
  Check(p_limiter.ObservePressure(0.8) == PressureLevel::kBusy,
        "limiter observes busy pressure");
  int write_allowed = 0;
  for (int i = 0; i < 8; ++i) {
    if (p_limiter.Consume(BucketScope::kAddress, BucketClass::kWrite, 9).allowed)
      ++write_allowed;
  }
  Check(write_allowed == 5, "busy pressure halves a discretionary burst (10 -> 5)");
  int proven_allowed = 0;
  for (int i = 0; i < 12; ++i) {
    if (p_limiter.Consume(BucketScope::kAddress, BucketClass::kProvenGame, 9).allowed)
      ++proven_allowed;
  }
  Check(proven_allowed == 10, "busy pressure keeps proven game traffic at its full burst");
  p_limiter.ObservePressure(0.95);
  now += 1000;
  int critical_allowed = 0;
  for (int i = 0; i < 5; ++i) {
    if (p_limiter.Consume(BucketScope::kAddress, BucketClass::kWrite, 10).allowed)
      ++critical_allowed;
  }
  Check(critical_allowed == 2,
        "critical pressure shrinks discretionary traffic to a quarter burst (2.5)");
  const std::string status = p_limiter.StatusJson();
  Check(status.find("\"rate_drops\":{") != std::string::npos &&
            status.find("\"pressure\":{\"level\":\"critical\"") != std::string::npos &&
            status.find("\"buckets\":{\"size\":") != std::string::npos,
        "limiter status exposes drops, pressure and bucket counters");
}

void TestLimiterGrowthAndLru() {
  int64_t now = 1000;
  auto clock = [&] { return now; };
  LimiterOptions options;
  options.max_buckets = 64;
  options.bucket_idle_ms = 600000;
  options.sweep_interval_ms = 1000;
  options.policies[static_cast<size_t>(BucketClass::kLeaderboardWrite)] = {1.0, 10.0, false};
  Limiter limiter(options, clock);
  const uint32_t ip = 0xCB007109u;  // 203.0.113.9
  const uint32_t net = 0xCB007100u;
  uint64_t allowed = 0;
  for (uint64_t owner = 1; owner <= 10000; ++owner) {
    if (limiter.Consume({{BucketScope::kAddress, ip}, {BucketScope::kNetwork, net},
                         {BucketScope::kOwner, owner}},
                        BucketClass::kLeaderboardWrite)
            .allowed)
      ++allowed;
  }
  const LimiterStats stats = limiter.stats();
  Check(allowed == 10 && stats.allowed == 10 && stats.denied == 9990,
        "one address with 10,000 random owners is limited to its burst");
  Check(limiter.bucket_count() <= 12 && stats.peak_buckets <= 12 && stats.evictions == 0,
        "refused requests do not create owner buckets and the table stays bounded");
  Check(stats.sweeps <= 1 && limiter.AllowedCount(BucketClass::kLeaderboardWrite) == 10,
        "sweeps are interval-based and allowed traffic is counted per class");
  const std::string status = limiter.StatusJson();
  Check(status.find("\"allowed\":{") != std::string::npos &&
            status.find("\"busiest_addresses\":{") != std::string::npos &&
            status.find("203.0.113.x") != std::string::npos &&
            status.find("203.0.113.9") == std::string::npos &&
            status.find("\"count\":10") != std::string::npos,
        "limiter status reports allowed counts and the masked busiest address");
  now += 1000;
  Check(limiter.Consume(BucketScope::kAddress, BucketClass::kLeaderboardWrite, ip).allowed &&
            limiter.stats().sweeps >= 1,
        "the sweep runs on its interval");

  // Multi-key request at capacity must not evict a key of the current call.
  now = 0;
  LimiterOptions cap_options;
  cap_options.max_buckets = 2;
  cap_options.bucket_idle_ms = 1000000;
  cap_options.sweep_interval_ms = 100000;
  cap_options.policies[static_cast<size_t>(BucketClass::kRead)] = {0.001, 2.0, false};
  Limiter cap(cap_options, clock);
  Check(cap.Consume(BucketScope::kAddress, BucketClass::kRead, 1).allowed,
        "capacity fixture first key");
  now = 1;
  Check(cap.Consume(BucketScope::kAddress, BucketClass::kRead, 2).allowed,
        "capacity fixture second key");
  now = 2;
  Check(cap.Consume({{BucketScope::kAddress, 1}, {BucketScope::kOwner, 9}},
                    BucketClass::kRead)
            .allowed &&
            cap.bucket_count() == 2,
        "a multi-key request at capacity protects its existing key from eviction");
  now = 3;
  Check(cap.Consume({{BucketScope::kAddress, 3}, {BucketScope::kNetwork, 3}},
                    BucketClass::kRead)
            .allowed &&
            cap.bucket_count() == 2,
        "a two-key request on a full table evicts old keys and succeeds");

  // A new address key must not evict an existing /24 bucket of the same call
  // when that /24 sits at the front of a full table with its tokens spent.
  now = 0;
  LimiterOptions net_options;
  net_options.max_buckets = 2;
  net_options.bucket_idle_ms = 1000000;
  net_options.sweep_interval_ms = 100000;
  net_options.policies[static_cast<size_t>(BucketClass::kRead)] = {0.001, 1.0, false};
  Limiter net_cap(net_options, clock);
  Check(net_cap.Consume(BucketScope::kNetwork, BucketClass::kRead, 0xCB007100u).allowed,
        "capacity fixture spends the /24 bucket");
  now = 1;
  Check(net_cap.Consume(BucketScope::kOwner, BucketClass::kRead, 5).allowed,
        "capacity fixture fills the table behind the /24 bucket");
  now = 2;
  Check(!net_cap
             .Consume({{BucketScope::kAddress, 0xCB007101u},
                       {BucketScope::kNetwork, 0xCB007100u}},
                      BucketClass::kRead)
             .allowed,
        "a new address at capacity protects an existing /24 bucket at the LRU front");
  Check(net_cap.bucket_count() == 2 &&
            !net_cap.Consume(BucketScope::kNetwork, BucketClass::kRead, 0xCB007100u).allowed,
        "the protected /24 bucket keeps its spent tokens after the refused call");

  now = 0;
  LimiterOptions owner_cap_options;
  owner_cap_options.max_buckets = 2;
  owner_cap_options.bucket_idle_ms = 1000000;
  owner_cap_options.sweep_interval_ms = 100000;
  owner_cap_options.policies[static_cast<size_t>(BucketClass::kRead)] = {0.001, 1.0, false};
  Limiter owner_cap(owner_cap_options, clock);
  Check(owner_cap.Consume(BucketScope::kOwner, BucketClass::kRead, 9).allowed,
        "capacity fixture spends the owner bucket");
  now = 1;
  Check(owner_cap.Consume(BucketScope::kNetwork, BucketClass::kRead, 0xCB007100u).allowed,
        "capacity fixture fills the table behind the owner bucket");
  now = 2;
  Check(!owner_cap
             .Consume({{BucketScope::kAddress, 0xCB007102u}, {BucketScope::kOwner, 9}},
                      BucketClass::kRead)
             .allowed,
        "a new address at capacity protects an existing owner bucket at the LRU front");
  Check(owner_cap.bucket_count() == 2 &&
            !owner_cap.Consume(BucketScope::kOwner, BucketClass::kRead, 9).allowed,
        "the protected owner bucket keeps its spent tokens after the refused call");
}

void TestBanListAndReloader() {
  uint32_t ip = 0;
  Check(ParseIpv4Host("203.0.113.5", &ip) && FormatIpv4Host(ip) == "203.0.113.5",
        "IPv4 parse and format");
  Check(!ParseIpv4Host("203.0.113.256", &ip) && !ParseIpv4Host("203.0.113", &ip),
        "invalid IPv4 rejected");

  const std::string canonical =
      "# larecomp-bans-v1\n"
      "\n"
      "ip 203.0.113.9 until=0 source=manual reason=\"test ip\" id=1\n"
      "net 198.51.100.0/24 until=0 source=manual reason=net id=2\n"
      "nick Driver until=2000000000 source=auto:relay reason=\"chat flood\" id=3\n"
      "key " + Hex64('A') + " until=0 source=manual reason=key id=4\n"
      "ride 52000001 until=0 source=manual reason=ride id=5\n"
      "owner 0123456789abcdef until=0 source=manual reason=owner id=6\n"
      "mute nick PlayerOne until=0 source=manual reason=mute id=7\n";
  ParsedBanList parsed = ParseBanList(canonical);
  Check(parsed.ok && parsed.entries.size() == 7 && parsed.ignored_lines == 0,
        "canonical ban list parses all kinds");
  if (parsed.entries.size() == 7) {
    Check(parsed.entries[0].kind == BanKind::kIp && parsed.entries[0].ip == 0xCB007109u &&
              parsed.entries[0].reason == "test ip" && parsed.entries[0].id == "1",
          "canonical ip entry fields");
    Check(parsed.entries[1].kind == BanKind::kNet && parsed.entries[1].prefix == 24 &&
              parsed.entries[1].target == "198.51.100.0/24",
          "canonical net CIDR entry fields");
    Check(parsed.entries[2].kind == BanKind::kNic && parsed.entries[2].nick == "driver" &&
              parsed.entries[2].until == 2000000000,
          "canonical nick entry is normalized and timed");
    Check(parsed.entries[3].kind == BanKind::kKey && parsed.entries[3].key == Hex64('a'),
          "canonical key entry is lowercase hex");
    Check(parsed.entries[4].kind == BanKind::kRide && parsed.entries[4].ride == 0x52000001u,
          "canonical ride entry");
    Check(parsed.entries[5].kind == BanKind::kOwner &&
              parsed.entries[5].owner == 0x0123456789ABCDEFull,
          "canonical owner entry");
    Check(parsed.entries[6].kind == BanKind::kMute &&
              parsed.entries[6].mute_kind == BanKind::kNic,
          "canonical mute entry keeps its target kind");
  }
  BanSnapshot snapshot(parsed.entries);
  const int64_t now_unix = 1'700'000'000;
  Check(snapshot.IsBannedAddress(0xCB007109u, now_unix) &&
            snapshot.IsBannedAddress(0xC6336455u, now_unix) &&
            !snapshot.IsBannedAddress(0xC6336501u, now_unix),
        "ip and /24 bans match addresses");
  Check(snapshot.IsBannedNick("driver", now_unix) &&
            !snapshot.IsBannedNick("other", now_unix),
        "nick ban matches normalized nick");
  Check(snapshot.IsBannedKey(Hex64('a'), now_unix) &&
            snapshot.IsBannedRide(0x52000001u, now_unix) &&
            snapshot.IsBannedOwner(0x0123456789ABCDEFull, now_unix),
        "key, ride and owner bans match");
  Check(snapshot.IsMutedNick("playerone", now_unix) &&
            !snapshot.IsMutedNick("driver", now_unix),
        "mute entries are separate from bans");
  Check(snapshot.ActiveCount(now_unix) == 7,
        "active count includes permanent and unexpired entries");
  Check(!snapshot.IsBannedNick("driver", 2'000'000'000) &&
            snapshot.ActiveCount(2'000'000'000) == 6,
        "expired timed ban stops matching and counting");

  const BanEntry roundtrip = [&] {
    BanEntry e;
    e.kind = BanKind::kIp;
    e.ip = 0xCB00710Au;
    e.target = "203.0.113.10";
    e.until = 1234;
    e.source = "auto:rmr";
    e.reason = "has space and # and \"quote\"";
    e.id = "req-1";
    return e;
  }();
  const std::string line = FormatBanEntry(roundtrip);
  ParsedBanList rt = ParseBanList("# larecomp-bans-v1\n" + line + "\n");
  Check(rt.ok && rt.entries.size() == 1 && rt.entries[0].reason == roundtrip.reason &&
            rt.entries[0].source == roundtrip.source && rt.entries[0].id == roundtrip.id &&
            rt.entries[0].until == 1234,
        "formatted ban entry keeps quoted fields through encoding");

  ParsedBanList legacy = ParseBanList(
      "# old relay file\n"
      "203.0.113.5\n"
      "198.51.100.7 # trailing comment\n"
      "bad line here\n");
  Check(legacy.ok && legacy.entries.size() == 2 && legacy.ignored_lines == 1 &&
            legacy.entries[0].kind == BanKind::kIp && legacy.entries[0].source == "legacy" &&
            legacy.entries[1].ip == 0xC6336407u,
        "legacy plain IPv4 lines parse and malformed lines are skipped");
  Check(!ParseBanList("# larecomp-bans-v2\nip 203.0.113.5\n").ok,
        "an unsupported ban-list version is rejected");
  Check(!ParseBanList(std::string("ip 203.0.113.5\0", 16)).ok,
        "NUL in a ban file is rejected");

  // Fake filesystem reader + fake clock: last-good, once-only error logging,
  // polling interval and recovery.
  struct FakeFile {
    bool missing = true;
    bool error = false;
    bool too_large = false;
    std::string content;
  } fake;
  std::vector<std::string> logs;
  int64_t now_ms = 1000;
  BanReloaderOptions ropts;
  ropts.interval_ms = 1000;
  BanFileReader reader = [&](const fs::path&) {
    BanReadResult r;
    if (fake.error) {
      r.error = "permission denied";
      return r;
    }
    if (fake.missing) {
      r.ok = true;
      r.missing = true;
      return r;
    }
    r.ok = true;
    r.content = fake.too_large ? std::string(1024 * 1024, 'x') : fake.content;
    return r;
  };
  auto clock = [&] { return now_ms; };
  BanListReloader reloader(fs::path("/fake/env/bans.txt"), clock, ropts, reader,
                           [&](const std::string& line) { logs.push_back(line); });
  Check(reloader.ReloadNow() == BanReloadResult::kLoaded &&
            reloader.status().loaded && reloader.status().active == 0,
        "a missing ban file is an empty good snapshot");
  Check(logs.size() == 1 && logs[0].find("loaded 0") != std::string::npos,
        "initial empty load logs once");
  fake.missing = false;
  fake.content = "203.0.113.5\n";
  Check(reloader.MaybeReload() == BanReloadResult::kNotDue,
        "reload is not due before the interval");
  now_ms += 1000;
  Check(reloader.MaybeReload() == BanReloadResult::kLoaded &&
            reloader.snapshot()->IsBannedAddress(0xCB007105u, now_ms / 1000) &&
            reloader.status().reloads == 2 && reloader.status().active == 1,
        "reload swaps in the new snapshot after one second");
  Check(logs.size() == 2 && logs.back().find("loaded 1") != std::string::npos,
        "changed list logs the loaded count once");
  fake.content = "# larecomp-bans-v2\nip 203.0.113.5\n";
  const size_t logs_before_bad = logs.size();
  now_ms += 1000;
  Check(reloader.MaybeReload() == BanReloadResult::kError &&
            reloader.status().reload_errors == 1 &&
            reloader.snapshot()->IsBannedAddress(0xCB007105u, now_ms / 1000),
        "a bad list keeps the last good snapshot and counts the error");
  const size_t logs_after_bad = logs.size();
  Check(logs.size() == logs_before_bad + 1 &&
            logs.back().find("cannot load") != std::string::npos,
        "the reload error is logged");
  now_ms += 1000;
  Check(reloader.MaybeReload() == BanReloadResult::kError &&
            reloader.status().reload_errors == 2 && logs.size() == logs_after_bad,
        "the same reload error increments the counter but logs once");
  fake.content = "203.0.113.6\n";
  fake.error = true;
  now_ms += 1000;
  Check(reloader.MaybeReload() == BanReloadResult::kError &&
            reloader.status().reload_errors == 3 &&
            logs.size() == logs_after_bad + 1,
        "a different read error logs once and keeps last good");
  fake.error = false;
  fake.content = "net 198.51.100.0/24\nbad line\n";
  now_ms += 1000;
  Check(reloader.MaybeReload() == BanReloadResult::kLoaded &&
            reloader.status().reload_errors == 3 && reloader.status().last_error.empty() &&
            reloader.status().ignored_lines == 1 &&
            reloader.snapshot()->IsBannedAddress(0xC6336401u, now_ms / 1000) &&
            !reloader.snapshot()->IsBannedAddress(0xCB007105u, now_ms / 1000),
        "a good list recovers, swaps the snapshot and tracks malformed lines");
  const std::string rstatus = reloader.StatusJson();
  Check(rstatus.find("\"reload_errors\":3") != std::string::npos &&
            rstatus.find("\"reloaded_at\":") != std::string::npos &&
            rstatus.find("\"active\":1") != std::string::npos &&
            rstatus.find("\"ignored_lines\":1") != std::string::npos,
        "ban reloader status exposes active, errors, reloaded_at and ignored lines");

  fake.missing = true;
  now_ms += 1000;
  const size_t before_missing = logs.size();
  Check(reloader.MaybeReload() == BanReloadResult::kError &&
            reloader.status().reload_errors == 4 &&
            logs.size() == before_missing + 1 &&
            reloader.snapshot()->IsBannedAddress(0xC6336401u, now_ms / 1000) &&
            logs.back().find("missing") != std::string::npos,
        "a missing file after a non-empty load keeps the last good list");
  now_ms += 1000;
  Check(reloader.MaybeReload() == BanReloadResult::kError &&
            reloader.status().reload_errors == 5 && logs.size() == before_missing + 1,
        "the repeated missing-file error counts but logs once");
  fake.missing = false;
  fake.content = "{\"not\":\"a ban\"}\nthis is not a ban either\n";
  now_ms += 1000;
  const size_t before_invalid = logs.size();
  Check(reloader.MaybeReload() == BanReloadResult::kError &&
            reloader.status().reload_errors == 6 &&
            logs.size() == before_invalid + 1 &&
            reloader.snapshot()->IsBannedAddress(0xC6336401u, now_ms / 1000) &&
            logs.back().find("no valid entries") != std::string::npos,
        "an all-unparsable file after a non-empty load keeps the last good list");
  now_ms += 1000;
  Check(reloader.MaybeReload() == BanReloadResult::kError &&
            reloader.status().reload_errors == 7 && logs.size() == before_invalid + 1,
        "the repeated all-unparsable error counts but logs once");
  fake.content = "";
  now_ms += 1000;
  Check(reloader.MaybeReload() == BanReloadResult::kLoaded &&
            reloader.snapshot()->size() == 0 && reloader.status().reload_errors == 7,
        "an explicit empty file clears the list after an error");

  // Real through-path reload: replace the file by rename and see new bans.
  const fs::path dir = ScratchDir("bans");
  const fs::path bans = dir / "bans.txt";
  {
    std::ofstream out(bans, std::ios::binary);
    out << "203.0.113.5\n";
  }
  int64_t file_now = 1000;
  BanListReloader real(bans, [&] { return file_now; }, ropts);
  Check(real.ReloadNow() == BanReloadResult::kLoaded &&
            real.snapshot()->IsBannedAddress(0xCB007105u, 1),
        "real file loads through its path");
  const fs::path replacement = dir / "bans.txt.new";
  {
    std::ofstream out(replacement, std::ios::binary);
    out << "203.0.113.6\n";
  }
  std::error_code ec;
  fs::remove(bans, ec);
  fs::rename(replacement, bans, ec);
  file_now += 1000;
  Check(real.MaybeReload() == BanReloadResult::kLoaded &&
            !real.snapshot()->IsBannedAddress(0xCB007105u, 2) &&
            real.snapshot()->IsBannedAddress(0xCB007106u, 2),
        "reload reads the path again after a replacement");
  BanReloaderOptions tiny_opts;
  tiny_opts.max_file_bytes = 4;
  BanListReloader limited(bans, [&] { return file_now; }, tiny_opts);
  Check(limited.ReloadNow() == BanReloadResult::kError &&
            limited.status().last_error.find("too large") != std::string::npos,
        "the default reader rejects a file over the size cap");

  // Default clock is the Unix clock: an expired timed ban is not active and
  // status reports a real Unix timestamp.
  const fs::path unix_dir = ScratchDir("bans_unix");
  const fs::path unix_bans = unix_dir / "bans.txt";
  const int64_t unix_now = UnixNowMs() / 1000;
  {
    std::ofstream out(unix_bans, std::ios::binary);
    out << "ride 52000001 until=" << (unix_now - 100) << " source=test\n";
  }
  BanListReloader unix_loader(unix_bans);
  Check(unix_loader.ReloadNow() == BanReloadResult::kLoaded &&
            unix_loader.status().loaded_at_unix > 1600000000 &&
            unix_loader.NowUnixSeconds() > 1600000000 &&
            !unix_loader.snapshot()->IsBannedRide(0x52000001u, unix_now) &&
            unix_loader.status().active == 0,
        "the ban reloader defaults to the Unix clock");
  fs::remove_all(unix_dir, ec);

  // The reader and logger run outside the reloader mutex: both may safely
  // inspect the snapshot while a reload is in progress.
  const fs::path open_dir = ScratchDir("bans_open");
  const fs::path open_bans = open_dir / "bans.txt";
  {
    std::ofstream out(open_bans, std::ios::binary);
    out << "203.0.113.5\n";
  }
  BanListReloader* reloader_ptr = nullptr;
  std::atomic<bool> reader_called_snapshot{false};
  std::atomic<int> logger_snapshot_size{0};
  bool reader_nonblocking = false;
  bool logger_nonblocking = false;
  std::vector<std::future<void>> pending_snapshots;
  BanFileReader open_reader = [&](const fs::path& path) {
    if (reloader_ptr) {
      auto probe = std::async(std::launch::async,
                              [&] { reloader_ptr->snapshot(); });
      if (probe.wait_for(std::chrono::milliseconds(1000)) ==
          std::future_status::ready) {
        probe.get();
        reader_called_snapshot.store(true);
        reader_nonblocking = true;
      } else {
        pending_snapshots.push_back(std::move(probe));
      }
    }
    BanReadResult r;
    std::ifstream in(path, std::ios::binary);
    r.ok = static_cast<bool>(in);
    if (in)
      r.content.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return r;
  };
  BanListReloader unlocked(
      open_bans, [&] { return file_now; }, ropts, open_reader,
      [&](const std::string&) {
        if (reloader_ptr) {
          auto probe = std::async(std::launch::async, [&] {
            logger_snapshot_size.store(
                static_cast<int>(reloader_ptr->snapshot()->size()));
          });
          if (probe.wait_for(std::chrono::milliseconds(1000)) ==
              std::future_status::ready) {
            probe.get();
            logger_nonblocking = true;
          } else {
            pending_snapshots.push_back(std::move(probe));
          }
        }
      });
  reloader_ptr = &unlocked;
  const bool unlocked_loaded = unlocked.ReloadNow() == BanReloadResult::kLoaded;
  for (auto& pending : pending_snapshots) pending.wait();
  Check(unlocked_loaded && reader_called_snapshot.load() && reader_nonblocking &&
            logger_nonblocking && logger_snapshot_size.load() == 1,
        "ban reload reads and logs outside the reloader mutex");
  fs::remove_all(open_dir, ec);
  fs::remove_all(dir, ec);
}

void TestRequestFileWriter() {
  const fs::path dir = ScratchDir("spool");
  const fs::path spool = dir / "spool.txt";
  {
    std::ofstream out(spool, std::ios::binary);
  }
  RequestFileWriter writer(spool, 16, 2);
  Check(writer.Append("one") && writer.Append("two"),
        "two bounded request lines append");
  Check(FileText(spool) == "one\ntwo\n", "request lines are appended to the fixed file");
  Check(!writer.Append("three") && FileText(spool) == "one\ntwo\n",
        "line cap refuses without writing");
  Check(writer.Clear() && FileText(spool).empty(), "clear truncates the fixed file");
  Check(writer.Append("three") && FileText(spool) == "three\n",
        "append works after clear");

  const fs::path small = dir / "small.txt";
  {
    std::ofstream out(small, std::ios::binary);
  }
  RequestFileWriter tiny(small, 6, 10);
  Check(tiny.Append("12345") && !tiny.Append("x") && FileText(small) == "12345\n",
        "byte cap refuses without partial append");
  Check(!tiny.Append("") && !tiny.Append("a\nb") && !tiny.Append(std::string("a\0b", 3)),
        "empty, newline and NUL request lines are rejected");
  Check(tiny.Clear(), "clear accepts the fixed regular file");

  const fs::path partial_path = dir / "partial.txt";
  {
    std::ofstream out(partial_path, std::ios::binary);
    out << "partial";
  }
  RequestFileWriter partial_writer(partial_path, 64, 4);
  Check(partial_writer.Append("next") && FileText(partial_path) == "partial\nnext\n",
        "append repairs a trailing partial line before the new line");

  const fs::path consumed_path = dir / "consumed.txt";
  {
    std::ofstream out(consumed_path, std::ios::binary);
    out << "one\ntwo\n";
  }
  RequestFileWriter consumed_writer(consumed_path, 64, 4);
  Check(consumed_writer.ClearConsumed(0) && FileText(consumed_path) == "one\ntwo\n",
        "clear consumed with zero keeps the file");
  Check(consumed_writer.ClearConsumed(4) && FileText(consumed_path) == "two\n",
        "clear consumed drops only the consumed prefix");
  Check(consumed_writer.ClearConsumed(4) && FileText(consumed_path).empty(),
        "clear consumed empties the file when everything was consumed");

  const fs::path hard_path = dir / "hard.txt";
  {
    std::ofstream out(hard_path, std::ios::binary);
    out << "keep\n";
  }
  const fs::path hard_link = dir / "hard-link.txt";
  std::error_code link_ec;
  fs::create_hard_link(hard_path, hard_link, link_ec);
  if (!link_ec) {
    RequestFileWriter hard_writer(hard_path);
    Check(!hard_writer.Append("x") && !hard_writer.Clear() &&
              FileText(hard_path) == "keep\n",
          "a spool file with more than one hard link is refused");
    fs::remove(hard_link, link_ec);
    Check(hard_writer.Append("repaired") && FileText(hard_path) == "keep\nrepaired\n",
          "the spool file works again with a single link");
  } else {
    Check(false, "create hard-link fixture for the spool writer test");
  }

#ifdef LARECOMP_SQLITE_TEST
  {
    const fs::path fsync_path = dir / "fsync.txt";
    {
      std::ofstream out(fsync_path, std::ios::binary);
    }
    std::atomic<bool> hook_called{false};
    std::atomic<bool> hook_on_other_thread{false};
    const auto main_thread = std::this_thread::get_id();
    RequestFileWriterTestFsyncHook() = [&] {
      hook_called.store(true);
      hook_on_other_thread.store(std::this_thread::get_id() != main_thread);
    };
    RequestFileWriter fsync_writer(fsync_path);
    Check(fsync_writer.Append("line"), "async fsync writer accepts a line");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!hook_called.load() && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    Check(hook_called.load() && hook_on_other_thread.load(),
          "spool fsync runs on a worker thread rather than the request thread");
    RequestFileWriterTestFsyncHook() = {};
  }
#endif

  const fs::path missing = dir / "missing.txt";
  RequestFileWriter absent(missing);
  Check(!absent.Append("x") && !fs::exists(missing),
        "writer never creates the spool file");
  RequestFileWriter directory_writer(dir);
  Check(!directory_writer.Append("x") && !directory_writer.Clear(),
        "a directory path is refused");

#ifndef _WIN32
  const fs::path target = dir / "target.txt";
  {
    std::ofstream out(target, std::ios::binary);
    out << "keep\n";
  }
  const fs::path link = dir / "link.txt";
  fs::create_symlink(target, link, link_ec);
  if (!link_ec) {
    RequestFileWriter symlink_writer(link);
    Check(!symlink_writer.Append("x") && !symlink_writer.Clear() &&
              FileText(target) == "keep\n",
          "a symlink spool path is refused and its target untouched");
  }
  const fs::path owned_path = dir / "owned.txt";
  {
    std::ofstream out(owned_path, std::ios::binary);
  }
  RequestFileWriter wrong_owner(owned_path, 64, 4,
                                static_cast<int64_t>(geteuid()) + 1);
  Check(!wrong_owner.Append("x") && !wrong_owner.Clear() &&
            FileText(owned_path).empty(),
        "the spool writer refuses a file whose owner does not match");
#endif
  std::error_code ec;
  fs::remove_all(dir, ec);
}

void TestLogAndStatusHelpers() {
  Counters counters;
  counters.Add("b", 2);
  counters.Add("a", 1);
  counters.Add("a");
  counters.Set("b", 7);
  Check(counters.Get("a") == 2 && counters.Get("b") == 7 &&
            counters.Get("missing") == 0,
        "counters add and set values");
  Check(counters.Json() == "{\"a\":2,\"b\":7}",
        "counter JSON is sorted and well formed");
  Counters escaped;
  escaped.Add("quote\"key", 1);
  Check(escaped.Json() == "{\"quote\\\"key\":1}", "counter keys are JSON escaped");

  int64_t now_ms = 0;
  RateLimitedLog log(2, 5000, [&] { return now_ms; });
  Check(log.Allow("a") && !log.Allow("a"),
        "rate-limited log emits once per key per interval");
  now_ms += 1000;
  Check(log.Allow("b"), "another key logs");
  Check(log.Allow("c") && log.size() == 2,
        "bounded log keys evict one entry instead of clearing");
  now_ms += 5000;
  Check(log.Allow("a") && log.stats().suppressed >= 1 && log.stats().evicted >= 1 &&
            log.size() <= 2,
        "rate-limited log refills after the interval and stays bounded");
  int64_t count_now = 0;
  RateLimitedLog counted(4, 5000, [&] { return count_now; });
  uint64_t folded = 0;
  Check(counted.Allow("k", &folded) && folded == 1,
        "rate-limited log reports one call on first emission");
  Check(!counted.Allow("k", &folded) && !counted.Allow("k", &folded),
        "rate-limited log suppresses calls within the interval");
  count_now += 5000;
  Check(counted.Allow("k", &folded) && folded == 3,
        "rate-limited log reports the real suppressed count on emission");

  Check(MaskAddress("203.0.113.5") == "203.0.113.x",
        "IPv4 service log masks the last octet");
  Check(MaskAddress("203.0.113.5:31002") == "203.0.113.x",
        "IPv4 with port masks the address");
  Check(MaskAddress("2001:db8::1") == "2001:db8:0::x",
        "IPv6 service log masks the interface identifier");
  Check(MaskAddress("not-an-address") == "[address hidden]",
        "invalid addresses are fully hidden");
  Check(MaskAddress("203.0.113.5", true) == "203.0.113.5",
        "full addresses only with the explicit opt-in");
  const std::string line =
      SummaryLine("rate", "rmr", "read", "203.0.113.5:31002", 4);
  Check(line.find("service=rmr") != std::string::npos &&
            line.find("class=read") != std::string::npos &&
            line.find("addr=203.0.113.x") != std::string::npos &&
            line.find("count=4") != std::string::npos,
        "summary line masks the address by default");
  Check(SummaryLine("rate", "rmr", "read", "203.0.113.5", 4, true).find("203.0.113.5") !=
            std::string::npos,
        "summary line can log the full address for an explicit opt-in");
}

}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  TestBucketsAndPressure();
  TestLimiterGrowthAndLru();
  TestBanListAndReloader();
  TestRequestFileWriter();
  TestLogAndStatusHelpers();
  std::printf("server abuse core: %d failure(s)\n", g_failures);
  return g_failures ? 1 : 0;
}
