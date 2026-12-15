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
}  // namespace rmr::client
