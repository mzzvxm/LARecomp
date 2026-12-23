#ifndef REXGLUE_HAS_XEO3_TARGET
#include "rmr_client.h"
#include "settings/immortal.h"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <random>
#include <thread>

#include "settings/larecomp_settings.h"
#include <rex/kernel/title_runtime.h>
#include <rex/xam/content_manager.h>
#include <rex/xam/user_profile.h>
#include <rex/path_settings.h>

#include "larecomp_log.h"
#include "../identity/identity_store.h"
#include "rmr_net.h"
#include "rmr_target.h"
#include "execute_rule.h"
#include "../online_enabled.h"
#include "rmr_store.h"
#include "../leaderboards/lb_client.h"

// mcla_online_enable / mcla_online_server belong to the fork SDK's online
// client (src/kernel/xam/mcla_online.cpp) and are read by name: declaring them
// would leave an unresolved external on the stock SDK, which has no online
// client. There they read as absent, online counts as off, and Rate My Ride
// uses the local store.

namespace rmr::client {

namespace fs = std::filesystem;

namespace {

fs::path UserRoot() {
  auto* rt = REX_RUNTIME();
  fs::path root = rt ? rex::GetPathSettings().user_root.Get() : fs::path{};
  if (root.empty()) {
    std::error_code ec;
    root = fs::current_path(ec);
  }
  return root;
}

// The profile directory the identity key sits in, named the way the SDK names the profile's content directory
// (IContentManager::ProfileDirName: the sanitized user_name, from the user_name setting).
std::string ProfileName() {
  auto* rt = REX_RUNTIME();
  std::string name = rt ? rt->GetContentManager().ProfileDirName(rt->GetUserProfile().GetXUID())
                        : rex::xam::UserProfile::ConfiguredName();
  return name.empty() ? std::string("default") : name;
}

Target ResolveTarget() {
  return ResolveTargetRule(larecomp::settings::rmr_server.Get(), larecomp::settings::rmr_server_port.Get(),
                           larecomp::OnlineEnabled(),
                           larecomp::cvar::GetFlagByName("mcla_online_server"));
}

// Never destroyed: the thread asking a server may outlive the game's shutdown.
Chooser& TheChooser() {
  static Chooser& chooser = *new Chooser(
      [](const Target& own) { return AnswersAt(own, net::kConnectTimeoutMs, kAskIoTimeoutMs, kAskAttempts); },
      [](const Target& own, const Target& used) {
        if (used.host == own.host)
          LARECOMP_APP_INFO("[rmr] {}:{} has Rate My Ride: rides, leaderboards and the tournament come from it",
                            own.host, own.port);
        else
          LARECOMP_APP_INFO("[rmr] no Rate My Ride at {}:{}: rides, leaderboards and the tournament come from {}:{}",
                            own.host, own.port, used.host, used.port);
      });
  return chooser;
}

std::string Describe(const Destination& d) {
  if (d.own.remote) return DescribeRemote(d);
  return "local store " + (UserRoot() / "ratemyride").string();
}

// ------------------------------------------------------------ local -------

std::mutex g_local_mutex;
std::unique_ptr<Store>& g_local = larecomp::Leak<std::unique_ptr<Store>>();

Store* LocalStore() {
  std::lock_guard<std::mutex> lock(g_local_mutex);
  if (!g_local) {
    auto store = std::make_unique<Store>(UserRoot() / "ratemyride");
    std::string error;
    if (!store->Open(&error)) {
      LARECOMP_APP_ERROR("[rmr] local store unavailable: {}", error);
      return nullptr;
    }
    LARECOMP_APP_INFO("[rmr] local store {} ({})", store->dir().string(), store->Summary());
    store->AttachBoards(lb::client::LocalStoreForAwards());
    g_local = std::move(store);
  }
  return g_local.get();
}

// Requests that change nothing on the server: asking twice is the same as asking once.
bool ReadOnly(Op op) {
  switch (op) {
    case Op::kTableSize:
    case Op::kByOwner:
    case Op::kRandom:
    case Op::kByRank:
    case Op::kDownload:
    case Op::kTournament:
    case Op::kRewards:
      return true;
    default:
      return false;
  }
}

// A long way to the server can drop a connect or a whole request now and then; a request the
// server cannot have run, or one that changes nothing, goes again before the game is told.
constexpr int kRideAttempts = 3;

Response Execute(const Target& target, const Request& req) {
  Response resp;
  const std::vector<uint8_t> body = EncodeRequest(req);
  std::vector<uint8_t> reply;
  const bool ok = ExecuteRide(target.remote, larecomp::OnlineEnabled, [&] {
    bool done = false;
    RetryRide(kRideAttempts, larecomp::OnlineEnabled, [&](int attempt) {
      net::PostResult r = net::Post(target.host, target.port, kHttpPath, body,
                                    net::kConnectTimeoutMs, net::kIoTimeoutMs);
      if (r.transport_ok && r.status == 200) {
        reply = std::move(r.body);
        resp = Response{};  // no error left over from an attempt before
        done = true;
        return RideAttempt::kDone;
      }
      const bool again = attempt < kRideAttempts &&
                         RideRetrySafe(r.sent, r.transport_ok, r.status, ReadOnly(req.op));
      LARECOMP_APP_WARN("[rmr] {} {}:{} (attempt {}/{}): {}{}", OpName(req.op), target.host,
                        target.port, attempt, kRideAttempts,
                        r.transport_ok ? "HTTP " + std::to_string(r.status) : r.error,
                        again ? "; trying again" : "");
      resp.err = !r.transport_ok ? (r.timed_out ? kTimedOut : kConnection) : kUnknown;
      return again ? RideAttempt::kRetry : RideAttempt::kDone;
    }, [](int attempt) { std::this_thread::sleep_for(std::chrono::seconds(attempt)); });
    return done;
  }, [&] {
    Store* store = LocalStore();
    if (!store) {
      resp.err = kUnknown;
      return false;
    }
    std::string line;
    reply = store->HandleWire(body, &line);
    if (Diag()) LARECOMP_APP_INFO("[rmr] local: {}", line);
    return true;
  });
  if (!ok) return resp;
  if (!DecodeResponse(reply, resp)) {
    LARECOMP_APP_WARN("[rmr] {}: undecodable reply ({} bytes)", OpName(req.op), reply.size());
    resp = Response{};
    resp.err = kUnknown;
  }
  return resp;
}

// ------------------------------------------------------------ worker ------

struct Job {
  Destination to;
  Request req;
  Done done;
};

std::mutex g_queue_mutex;
std::condition_variable g_queue_cv;
std::deque<Job>& g_queue = larecomp::Leak<std::deque<Job>>();
bool g_worker_started = false;

void WorkerMain() {
  for (;;) {
    Job job;
    {
      std::unique_lock<std::mutex> lock(g_queue_mutex);
      g_queue_cv.wait(lock, [] { return !g_queue.empty(); });
      job = std::move(g_queue.front());
      g_queue.pop_front();
    }
    job.done(Execute(job.to.Wait(), job.req));
  }
}

// ------------------------------------------------------------ identity ----

std::mutex g_token_mutex;
std::string& g_token_profile = larecomp::Leak<std::string>();
Token g_token{};

bool ParseHex(const std::string& hex, Token& out) {
  if (hex.size() != out.size() * 2) return false;
  for (size_t i = 0; i < out.size(); ++i) {
    unsigned v = 0;
    for (int k = 0; k < 2; ++k) {
      const char c = hex[i * 2 + k];
      v <<= 4;
      if (c >= '0' && c <= '9') v |= c - '0';
      else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
      else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
      else return false;
    }
    out[i] = static_cast<uint8_t>(v);
  }
  return true;
}

}  // namespace

bool Enabled() { return larecomp::settings::rmr_enabled.Get(); }
bool Diag() { return larecomp::settings::rmr_diag.Get(); }

Destination CurrentDestination() {
  Destination d;
  d.own = ResolveTarget();
  d.choice = TheChooser().For(larecomp::settings::rmr_server.Get(), d.own);
  return d;
}

fs::path UserDataRoot() { return UserRoot(); }

Token PlayerToken() {
  std::lock_guard<std::mutex> lock(g_token_mutex);
  const std::string profile = ProfileName();
  if (profile == g_token_profile) return g_token;

  // The token lives with the online identity, outside the save folder
  // (identity_store.h). Older builds kept it in the save folder: taken from
  // there once, then removed, so sharing a save no longer shares it.
  if (auto kept = larecomp::identity::RmrToken()) {
    g_token = *kept;
    g_token_profile = profile;
    return g_token;
  }

  const fs::path dir = UserRoot() / profile / "ratemyride";
  const fs::path file = dir / "identity.key";
  Token token{};
  bool ok = false;
  {
    std::ifstream f(file);
    std::string hex;
    ok = f && (f >> hex) && ParseHex(hex, token);
  }
  if (larecomp::identity::Loaded()) {
    if (!ok) {
      std::random_device rd;
      for (auto& b : token) b = static_cast<uint8_t>(rd());
    }
    larecomp::identity::SetRmrToken(token);
    if (larecomp::identity::RmrToken()) {
      std::error_code ec;
      if (ok) fs::remove(file, ec);
      LARECOMP_APP_INFO("[rmr] Rate My Ride identity for '{}' {} the online identity", profile,
                        ok ? "moved out of the save folder into" : "created with");
      g_token = token;
      g_token_profile = profile;
      return token;
    }
  }
  if (!ok) {
    std::random_device rd;
    std::mt19937_64 mix(static_cast<uint64_t>(
        std::chrono::high_resolution_clock::now().time_since_epoch().count()));
    for (auto& b : token) b = static_cast<uint8_t>(rd() ^ mix());
    std::error_code ec;
    fs::create_directories(dir, ec);
    std::ofstream f(file, std::ios::trunc);
    static const char* kHex = "0123456789abcdef";
    for (uint8_t b : token) f << kHex[b >> 4] << kHex[b & 15];
    f << "\n";
    if (f) {
      LARECOMP_APP_INFO("[rmr] new Rate My Ride identity for '{}' in {}", profile, file.string());
    } else {
      LARECOMP_APP_WARN("[rmr] cannot save the Rate My Ride identity to {}; it will change "
                        "next launch",
                        file.string());
    }
  }
  g_token = token;
  g_token_profile = profile;
  return token;
}

uint64_t PlayerOwnerKey() { return OwnerKeyFromToken(PlayerToken()); }

std::string DescribeTarget() { return Describe(CurrentDestination()); }

void Submit(Request&& req, Done done) {
  Job job{CurrentDestination(), std::move(req), std::move(done)};
  job.req.token = PlayerToken();
  std::lock_guard<std::mutex> lock(g_queue_mutex);
  if (!g_worker_started) {
    std::thread(WorkerMain).detach();
    g_worker_started = true;
  }
  g_queue.push_back(std::move(job));
  g_queue_cv.notify_one();
}

}  // namespace rmr::client

#else  // REXGLUE_HAS_XEO3_TARGET
// XEO3 stubs: the XEO3 DLL does not carry the Rate My Ride backend.

#include <rex/ppc/context.h>

#endif  // REXGLUE_HAS_XEO3_TARGET
