#ifndef REXGLUE_HAS_XEO3_TARGET
#include "lb_client.h"
#include "settings/immortal.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>

#include "settings/larecomp_settings.h"

#include "larecomp_log.h"
#include "lb_store.h"
#include "../rate_my_ride/rmr_client.h"
#include "../rate_my_ride/rmr_net.h"
#include "../rate_my_ride/execute_rule.h"
#include "../online_enabled.h"

namespace lb::client {

namespace fs = std::filesystem;

namespace {

constexpr int kWriteAttempts = 3;

struct Target {
  bool remote = false;
  std::string host;
  uint16_t port = 0;
};

Target From(const rmr::client::Target& t) { return Target{t.remote, t.host, t.port}; }

std::string Key(const Target& t) { return t.host + ":" + std::to_string(t.port); }

// Servers seen answering 404 on /lb/v1 (a Rate My Ride server from before the
// leaderboards). Guarded by the worker: only it touches this.
std::string& g_no_service = larecomp::Leak<std::string>();

std::mutex g_local_mutex;
std::unique_ptr<Store>& g_local = larecomp::Leak<std::unique_ptr<Store>>();

Store* LocalStore() {
  std::lock_guard<std::mutex> lock(g_local_mutex);
  if (!g_local) {
    auto store = std::make_unique<Store>(rmr::client::UserDataRoot() / "leaderboards");
    std::string error;
    if (!store->Open(&error)) {
      LARECOMP_APP_ERROR("[leaderboards] local store unavailable: {}", error);
      return nullptr;
    }
    LARECOMP_APP_INFO("[leaderboards] local store {} ({})", store->dir().string(), store->Summary());
    g_local = std::move(store);
  }
  return g_local.get();
}

Response RunLocal(const std::vector<uint8_t>& body, Op op) {
  Response resp;
  Store* store = LocalStore();
  if (!store) {
    resp.err = kUnknown;
    return resp;
  }
  std::string line;
  const std::vector<uint8_t> reply = store->HandleWire(body, &line);
  if (Diag()) LARECOMP_APP_INFO("[leaderboards] local: {}", line);
  if (!DecodeResponse(reply, resp)) {
    resp = Response{};
    resp.err = kUnknown;
  }
  DropInvalidColumns(resp);
  (void)op;
  return resp;
}

Response Execute(const Target& target, const Request& req) {
  const std::vector<uint8_t> body = EncodeRequest(req);
  const int attempts = req.op == Op::kWrite ? kWriteAttempts : 1;
  Response resp;
  resp.err = kConnection;
  using rmr::client::PostAction;
  return rmr::client::ExecuteLeaderboard(target.remote, g_no_service == Key(target), attempts,
      larecomp::OnlineEnabled, [&](int attempt, Response& result) {
    rmr::net::PostResult r = rmr::net::Post(target.host, target.port, kHttpPath, body,
                                            rmr::net::kConnectTimeoutMs, rmr::net::kIoTimeoutMs);
    if (r.transport_ok && r.status == 404) return PostAction::kNotFound;
    if (r.transport_ok && r.status == 200) {
      if (DecodeResponse(r.body, result)) {
        DropInvalidColumns(result);
        return PostAction::kDone;
      }
      LARECOMP_APP_WARN("[leaderboards] {}: undecodable reply ({} bytes)", OpName(req.op), r.body.size());
      result = Response{};
      result.err = kUnknown;
      return PostAction::kDone;
    }
    result = Response{};
    result.err = !r.transport_ok ? (r.timed_out ? kTimedOut : kConnection) : kUnknown;
    LARECOMP_APP_WARN("[leaderboards] {} {} (attempt {}/{}): {}", OpName(req.op), Key(target),
                      attempt, attempts, r.transport_ok ? "HTTP " + std::to_string(r.status) : r.error);
    // A write that went out and got no answer may have been applied: it is not sent a second time.
    return rmr::client::LeaderboardRetrySafe(req.op == Op::kWrite, r.sent, r.transport_ok, r.status)
               ? PostAction::kRetry
               : PostAction::kDone;
  }, [&] { return RunLocal(body, req.op); }, [&] {
    g_no_service = Key(target);
    LARECOMP_APP_WARN("[leaderboards] server {} has no leaderboards (an older larecomp_rmr_server); using "
                      "the local store until it is updated", Key(target));
  }, [](int attempt) { std::this_thread::sleep_for(std::chrono::seconds(2 * attempt)); }, resp);

}

struct Job {
  rmr::client::Destination to;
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
    Response resp = Execute(From(job.to.Wait()), job.req);
    if (job.done) job.done(std::move(resp));
  }
}

}  // namespace

Store* LocalStoreForAwards() { return LocalStore(); }

bool Enabled() { return larecomp::settings::leaderboards_enabled.Get(); }
bool Diag() { return larecomp::settings::leaderboards_diag.Get(); }

uint64_t PlayerOwnerKey() { return rmr::client::PlayerOwnerKey(); }

std::string DescribeTarget() {
  const rmr::client::Destination to = rmr::client::CurrentDestination();
  if (to.own.remote) return rmr::client::DescribeRemote(to);
  return "local store " + (rmr::client::UserDataRoot() / "leaderboards").string();
}

void Submit(Request&& req, Done done) {
  Job job{rmr::client::CurrentDestination(), std::move(req), std::move(done)};
  job.req.token = rmr::client::PlayerToken();
  std::lock_guard<std::mutex> lock(g_queue_mutex);
  if (!g_worker_started) {
    std::thread(WorkerMain).detach();
    g_worker_started = true;
  }
  g_queue.push_back(std::move(job));
  g_queue_cv.notify_one();
}

}  // namespace lb::client

#else  // REXGLUE_HAS_XEO3_TARGET
// XEO3 stubs: the XEO3 DLL does not carry the leaderboard backend.

#include <rex/ppc/context.h>

#endif  // REXGLUE_HAS_XEO3_TARGET
