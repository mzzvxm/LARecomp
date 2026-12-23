// A player's server without Rate My Ride: rides, leaderboards and the tournament then come from the
// official server.
//
// Asked only when no rmr_server is set and the player is on another server than the official one. That
// server's Rate My Ride port is asked once, off the caller's thread. What it says holds for as long as the
// player stays there, also when it fails later: one player's photos and times must not be split over two
// servers by a short outage.
//
// Header only and free of the SDK: the game, the online tool and the tests use the same rule.
#pragma once

#include <chrono>
#include <condition_variable>
#if defined(LARECOMP_TEST_BUILD)
#include <cstdio>
#include <cstdlib>
#endif
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../server_alias.h"
#include "rmr_net.h"
#include "rmr_protocol.h"
#include "rmr_target.h"

namespace rmr::client {

// How long the game gives one question, and how long a request waits for the choice.
inline constexpr int kAskIoTimeoutMs = 4000;
inline constexpr int kAskAttempts = 2;
inline constexpr std::chrono::milliseconds kChoiceLimit{16000};
// An official choice that nothing was sent to yet is asked again after this long.
inline constexpr std::chrono::minutes kAskAgainAfter{10};

// The official pair is server_alias.h's, which a test or a local run replaces with its own.
inline Target OfficialTarget() {
#if defined(LARECOMP_TEST_BUILD)
  if (larecomp::server_alias::Name() == larecomp::server_alias::kName) {
    std::fprintf(stderr, "a test chose the official server without putting its own in its place\n");
    std::abort();
  }
#endif
  Target t;
  t.remote = true;
  t.host = larecomp::server_alias::Name();
  t.port = kDefaultPort;
  return t;
}

inline bool AsksFirst(const std::string& server_setting, const Target& own) {
  return server_setting.empty() && own.remote && !larecomp::server_alias::IsOfficial(own.host);
}

// Whether a Rate My Ride server answers at `target`: one read request, sent again only when nothing came
// back. A server that says it is busy or that this address asks too often is one too.
inline bool AnswersAt(const Target& target, int connect_timeout_ms, int io_timeout_ms, int attempts) {
  Request request;
  request.op = Op::kTableSize;
  const std::vector<uint8_t> body = EncodeRequest(request);
  for (int attempt = 0; attempt < attempts; ++attempt) {
    const net::PostResult r =
        net::Post(target.host, target.port, kHttpPath, body, connect_timeout_ms, io_timeout_ms);
    if (!r.transport_ok) continue;
    if (r.status == 429 || r.status == 503) return true;
    Response response;
    return r.status == 200 && DecodeResponse(r.body, response);
  }
  return false;
}

using Ask = std::function<bool(const Target& own)>;
using Told = std::function<void(const Target& own, const Target& used)>;
// What takes the place of a server without Rate My Ride: OfficialTarget, or a test's stand-in.
using Official = std::function<Target()>;

// Where the requests of one stay on one server go. Thread safe.
class Choice {
 public:
  Choice(Target own, Told told, Official official, std::chrono::steady_clock::time_point made)
      : own_(std::move(own)), told_(std::move(told)), official_(std::move(official)), made_(made) {}

  const Target& own() const { return own_; }

  void Answer(bool theirs) { Decide(theirs ? own_ : official_()); }

  // For a request about to be sent. No answer within `limit` counts as no server.
  Target Wait(std::chrono::milliseconds limit = kChoiceLimit) {
    {
      std::unique_lock<std::mutex> lock(mutex_);
      sent_ = true;
      if (ready_.wait_for(lock, limit, [this] { return decided_; })) return used_;
    }
    Decide(official_());  // keeps an answer that came meanwhile
    std::lock_guard<std::mutex> lock(mutex_);
    return used_;
  }

  // Without waiting: false while the answer is still out.
  bool Peek(Target& used) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (decided_) used = used_;
    return decided_;
  }

  // Official, nothing sent yet and old enough to ask again.
  bool Stale(std::chrono::steady_clock::time_point now) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return decided_ && !sent_ && used_.host != own_.host && now - made_ >= kAskAgainAfter;
  }

 private:
  void Decide(Target used) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (decided_) return;  // the first answer holds
      decided_ = true;
      used_ = used;
    }
    ready_.notify_all();
    if (told_) told_(own_, used);
  }

  const Target own_;
  const Told told_;
  const Official official_;
  const std::chrono::steady_clock::time_point made_;
  mutable std::mutex mutex_;
  std::condition_variable ready_;
  bool decided_ = false;
  bool sent_ = false;
  Target used_;
};

// The choice for the server the player is on now. Thread safe; it never waits.
class Chooser {
 public:
  explicit Chooser(Ask ask, Told told = {}, Official official = OfficialTarget)
      : ask_(std::move(ask)), told_(std::move(told)), official_(std::move(official)) {}

  // Null when there is nothing to ask: what was chosen before is then forgotten, as it is on any change of
  // server.
  std::shared_ptr<Choice> For(const std::string& server_setting, const Target& own,
                              std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!AsksFirst(server_setting, own)) {
      current_.reset();
      return nullptr;
    }
    if (current_ && current_->own().host == own.host && current_->own().port == own.port && !current_->Stale(now))
      return current_;
    current_ = std::make_shared<Choice>(own, told_, official_, now);
    std::thread([choice = current_, ask = ask_] { choice->Answer(ask(choice->own())); }).detach();
    return current_;
  }

 private:
  const Ask ask_;
  const Told told_;
  const Official official_;
  std::mutex mutex_;
  std::shared_ptr<Choice> current_;
};

// The destination of a request made now.
struct Destination {
  Target own;
  std::shared_ptr<Choice> choice;  // null: `own` is where it goes

  // Where to send it. Waits for the choice: not for the game's or the render thread.
  Target Wait() const { return choice ? choice->Wait() : own; }

  // For the log and the screen: false, with `own` in `used`, while the choice is still out.
  bool Peek(Target& used) const {
    used = own;
    return !choice || choice->Peek(used);
  }
};

inline std::string DescribeRemote(const Destination& d) {
  Target used;
  const bool known = d.Peek(used);
  std::string text = "server " + used.host + ":" + std::to_string(used.port);
  if (!known)
    text += " (asking whether it has Rate My Ride)";
  else if (used.host != d.own.host)
    text += " (" + d.own.host + " has no Rate My Ride)";
  return text;
}

}  // namespace rmr::client
