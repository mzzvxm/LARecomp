#pragma once

namespace rmr::client {

enum class PostAction { kDone, kRetry, kNotFound };

template <typename Online, typename Post, typename Local>
auto ExecuteRide(bool remote, Online online, Post post, Local local) {
  if (remote && online()) return post();
  return local();
}

template <typename Online, typename Post, typename Local, typename Missing, typename Wait, typename Response>
Response ExecuteLeaderboard(bool remote, bool no_service, int attempts, Online online, Post post,
                            Local local, Missing missing, Wait wait, Response response) {
  if (!remote || !online() || no_service) return local();
  for (int attempt = 1; attempt <= attempts; ++attempt) {
    if (!online()) return response;
    const auto action = post(attempt, response);
    if (action == PostAction::kNotFound) {
      missing();
      return local();
    }
    if (action == PostAction::kDone) return response;
    if (attempt < attempts) wait(attempt);
  }
  return response;
}

// Whether a ride request that failed may go out again. The server never ran it when nothing
// connected or the request did not all go out, when its connection pool refused the connection
// with a 503 before reading it (http_connections.h, Reject), or when it answered 400, which is
// only for a request it could not read: those go again whatever they do. Any other answer is
// the server's word. A request that went out with no answer back may have run, so only one
// that changes nothing goes again.
inline bool RideRetrySafe(bool sent, bool transport_ok, int status, bool read_only) {
  if (transport_ok) return status == 400 || status == 503;
  return !sent || read_only;
}

// Whether a leaderboard request that failed may go out again. A read always may. A write may add to what the
// board holds (a sum, a count), so it goes again only when RideRetrySafe says the server cannot have run it.
inline bool LeaderboardRetrySafe(bool write, bool sent, bool transport_ok, int status) {
  return !write || RideRetrySafe(sent, transport_ok, status, false);
}

enum class RideAttempt { kDone, kRetry };

// Sends a ride request up to `attempts` times, waiting between them, until one is done or the
// player went offline.
template <typename Online, typename Try, typename Wait>
void RetryRide(int attempts, Online online, Try try_once, Wait wait) {
  for (int attempt = 1; attempt <= attempts; ++attempt) {
    if (try_once(attempt) == RideAttempt::kDone || attempt == attempts) return;
    wait(attempt);
    if (!online()) return;
  }
}
}  // namespace rmr::client
